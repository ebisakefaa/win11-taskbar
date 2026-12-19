#include <gio/gdesktopappinfo.h>
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <gio/gio.h>
#include <libwnck/libwnck.h>
#include <X11/Xatom.h>
#include <string.h>
#include <time.h>
#include <glib-unix.h>
#include <signal.h>
#include <cairo.h>

#define BAR_HEIGHT     54
#define BOTTOM_GAP     0
#define SIDE_MARGIN    0
#define APP_ICON_SZ    36
#define MENU_WIDTH     580
#define MENU_HEIGHT    600
#define NOTIF_WIDTH    340
#define NOTIF_HEIGHT   490

typedef struct {
  GtkWidget  *window;
  GtkWidget  *bar;
  GtkWidget  *apps_box;
  GtkWidget  *start_btn;
  GtkWidget  *kbd_label;
  GtkWidget  *kbd_btn;
  GtkWidget  *kbd_win;
  GtkWidget  *clock_label;
  GtkWidget  *qs_wifi_img;
  GtkWidget  *qs_vol_img;
  GtkWidget  *qs_bat_img;
  GtkWidget  *start_menu;
  GtkWidget  *start_search;
  gint        search_sel_idx;
  GtkWidget  *start_stack;
  GtkWidget  *pinned_grid;
  GtkWidget  *rec_grid;
  GtkWidget  *all_apps_list;
  GtkWidget  *power_popover;
  GtkWidget  *notif_win;
  GtkWidget  *task_view_win;
  GtkWidget  *notif_list;
  GtkWidget  *dnd_switch;
  WnckHandle *wnck_handle;
  WnckScreen *screen;
  GHashTable *app_buttons;     /* WnckWindow* -> GtkWidget* */
  GHashTable *pinned_buttons;  /* desktop_id  -> GtkWidget* */
  GPtrArray  *pinned_ids;      /* char* */
  gboolean    syncing_search;
} Taskbar;

static void
free_str_notify (gpointer data, GClosure *closure)
{
  (void) closure;
  g_free (data);
}

static void
unref_obj_notify (gpointer data, GClosure *closure)
{
  (void) closure;
  if (data != NULL)
    g_object_unref (data);
}


static const GtkTargetEntry dnd_targets[] = {
  { "win11-taskbar-app", GTK_TARGET_SAME_APP, 1 }
};

/* ---------- Forward declarations ---------- */
static void show_start_menu (Taskbar *tb, const gchar *initial_query);
static void update_active_highlight (Taskbar *tb);
static void pin_app_id (Taskbar *tb, const gchar *desktop_id);
static void unpin_app_id (Taskbar *tb, const gchar *desktop_id);
static gboolean is_app_pinned (Taskbar *tb, const gchar *desktop_id);

static gchar *
get_pinned_file_path (void)
{
  gchar *dir = g_build_filename (g_get_user_config_dir (), "win11-taskbar", NULL);
  g_mkdir_with_parents (dir, 0755);
  gchar *path = g_build_filename (dir, "pinned.txt", NULL);
  g_free (dir);
  return path;
}

static void
save_pinned_ids (Taskbar *tb)
{
  GString *s = g_string_new ("");
  for (guint i = 0; i < tb->pinned_ids->len; i++)
    g_string_append_printf (s, "%s\n", (const gchar *) g_ptr_array_index (tb->pinned_ids, i));
  gchar *path = get_pinned_file_path ();
  g_file_set_contents (path, s->str, (gssize) s->len, NULL);
  g_free (path);
  g_string_free (s, TRUE);
}

static void
load_pinned_ids (Taskbar *tb)
{
  gchar *path = get_pinned_file_path ();
  gchar *contents = NULL;
  if (g_file_get_contents (path, &contents, NULL, NULL))
    {
      gchar **lines = g_strsplit (contents, "\n", -1);
      for (int i = 0; lines[i] != NULL; i++)
        {
          gchar *id = g_strstrip (lines[i]);
          if (id[0] != '\0')
            g_ptr_array_add (tb->pinned_ids, g_strdup (id));
        }
      g_strfreev (lines);
      g_free (contents);
    }
  g_free (path);
}

static gboolean
is_app_pinned (Taskbar *tb, const gchar *desktop_id)
{
  if (desktop_id == NULL)
    return FALSE;
  for (guint i = 0; i < tb->pinned_ids->len; i++)
    {
      if (g_strcmp0 (desktop_id, g_ptr_array_index (tb->pinned_ids, i)) == 0)
        return TRUE;
    }
  return FALSE;
}

static GAppInfo *
find_app_info_by_id (const gchar *desktop_id)
{
  if (desktop_id == NULL)
    return NULL;
  GList *apps = g_app_info_get_all ();
  GAppInfo *found = NULL;
  for (GList *l = apps; l != NULL; l = l->next)
    {
      GAppInfo *info = G_APP_INFO (l->data);
      if (g_strcmp0 (g_app_info_get_id (info), desktop_id) == 0)
        {
          found = g_object_ref (info);
          break;
        }
    }
  g_list_free_full (apps, g_object_unref);
  return found;
}

static gchar *
guess_desktop_id_for_window (WnckWindow *win)
{
  const gchar *cls = wnck_window_get_class_instance_name (win);
  const gchar *grp = wnck_window_get_class_group_name (win);
  if (cls == NULL && grp == NULL)
    return NULL;

  gchar *lcls = cls ? g_ascii_strdown (cls, -1) : NULL;
  gchar *lgrp = grp ? g_ascii_strdown (grp, -1) : NULL;
  gchar *matched = NULL;

  GList *apps = g_app_info_get_all ();
  /* Pass 1: exact StartupWMClass match (handles all current & future Chrome profiles) */
  for (GList *l = apps; l != NULL; l = l->next)
    {
      GAppInfo *info = G_APP_INFO (l->data);
      if (!G_IS_DESKTOP_APP_INFO (info))
        continue;
      const gchar *wm = g_desktop_app_info_get_startup_wm_class (G_DESKTOP_APP_INFO (info));
      if (wm == NULL || wm[0] == '\0')
        continue;
      if ((cls && g_ascii_strcasecmp (cls, wm) == 0) ||
          (grp && g_ascii_strcasecmp (grp, wm) == 0))
        {
          matched = g_strdup (g_app_info_get_id (info));
          break;
        }
    }

  /* Pass 2: fallback substring match on desktop ID / executable */
  for (GList *l = apps; matched == NULL && l != NULL; l = l->next)
    {
      GAppInfo *info = G_APP_INFO (l->data);
      const gchar *id = g_app_info_get_id (info);
      const gchar *exec = g_app_info_get_executable (info);
      gchar *lid = id ? g_ascii_strdown (id, -1) : NULL;
      gchar *lex = exec ? g_ascii_strdown (exec, -1) : NULL;

      if ((lcls && lid && strstr (lid, lcls)) ||
          (lcls && lex && strstr (lex, lcls)) ||
          (lgrp && lid && strstr (lid, lgrp)))
        {
          matched = g_strdup (id);
          g_free (lid);
          g_free (lex);
          break;
        }
      g_free (lid);
      g_free (lex);
    }
  g_list_free_full (apps, g_object_unref);
  g_free (lcls);
  g_free (lgrp);
  return matched;
}

static void
set_x11_strut (GtkWidget *window, gint bar_total_h, gint x_start, gint x_end)
{
  GdkWindow *gdk_win = gtk_widget_get_window (window);
  if (gdk_win == NULL || !GDK_IS_X11_WINDOW (gdk_win))
    return;

  Display *dpy = GDK_WINDOW_XDISPLAY (gdk_win);
  Window   xid = GDK_WINDOW_XID (gdk_win);

  Atom strut_partial = XInternAtom (dpy, "_NET_WM_STRUT_PARTIAL", False);
  Atom strut         = XInternAtom (dpy, "_NET_WM_STRUT", False);

  long data[12] = { 0 };
  data[3]  = bar_total_h;
  data[10] = x_start;
  data[11] = x_end;

  XChangeProperty (dpy, xid, strut_partial, XA_CARDINAL, 32, PropModeReplace, (unsigned char *) data, 12);
  XChangeProperty (dpy, xid, strut,         XA_CARDINAL, 32, PropModeReplace, (unsigned char *) data, 4);
}

static void
position_taskbar (Taskbar *tb)
{
  GdkDisplay *display = gdk_display_get_default ();
  GdkMonitor *monitor = gdk_display_get_primary_monitor (display);
  if (monitor == NULL)
    monitor = gdk_display_get_monitor (display, 0);

  GdkRectangle geom;
  gdk_monitor_get_geometry (monitor, &geom);

  gint width = geom.width - (SIDE_MARGIN * 2);
  gint x     = geom.x + SIDE_MARGIN;
  gint y     = geom.y + geom.height - BAR_HEIGHT - BOTTOM_GAP;

  GdkGeometry hints = { 0 };
  hints.min_width  = width;
  hints.max_width  = width;
  hints.min_height = BAR_HEIGHT;
  hints.max_height = BAR_HEIGHT;
  gtk_window_set_geometry_hints (GTK_WINDOW (tb->window), NULL, &hints,
                                 GDK_HINT_MIN_SIZE | GDK_HINT_MAX_SIZE);
  gtk_window_set_default_size (GTK_WINDOW (tb->window), width, BAR_HEIGHT);
  gtk_window_resize (GTK_WINDOW (tb->window), width, BAR_HEIGHT);
  gtk_window_move (GTK_WINDOW (tb->window), x, y);

  set_x11_strut (tb->window, BAR_HEIGHT + BOTTOM_GAP, x, x + width - 1);
}

static gboolean
update_clock (gpointer user_data)
{
  Taskbar *tb = user_data;
  time_t now = time (NULL);
  struct tm *tm = localtime (&now);
  char buf[64];
  strftime (buf, sizeof (buf), "%I:%M %p\n%b %d, %Y", tm);
  gtk_label_set_text (GTK_LABEL (tb->clock_label), buf);
  return G_SOURCE_CONTINUE;
}

/* ---------- Drag-and-drop with real floating icon ---------- */
static void
on_drag_begin (GtkWidget *widget, GdkDragContext *ctx, gpointer user_data)
{
  (void) user_data;
  GdkPixbuf *pix = g_object_get_data (G_OBJECT (widget), "drag-pixbuf");
  if (pix != NULL)
    gtk_drag_set_icon_pixbuf (ctx, pix, gdk_pixbuf_get_width (pix) / 2, gdk_pixbuf_get_height (pix) / 2);
}

static void
on_drag_data_get (GtkWidget *widget, GdkDragContext *ctx, GtkSelectionData *data,
                  guint info, guint time_stamp, gpointer user_data)
{
  (void) ctx;
  (void) info;
  (void) time_stamp;
  (void) user_data;
  gtk_selection_data_set (data, gdk_atom_intern_static_string ("win11-taskbar-app"),
                          8, (const guchar *) &widget, sizeof (widget));
}

static void
on_drag_data_received (GtkWidget *dest_btn, GdkDragContext *ctx, gint x, gint y,
                       GtkSelectionData *data, guint info, guint time_stamp, gpointer user_data)
{
  Taskbar *tb = user_data;
  (void) y;
  (void) info;

  if (data != NULL && gtk_selection_data_get_length (data) == sizeof (GtkWidget *))
    {
      GtkWidget *src_btn = NULL;
      memcpy (&src_btn, gtk_selection_data_get_data (data), sizeof (src_btn));
      if (src_btn != NULL && src_btn != dest_btn)
        {
          gint src_pos = 0, dest_pos = 0;
          gtk_container_child_get (GTK_CONTAINER (tb->apps_box), src_btn, "position", &src_pos, NULL);
          gtk_container_child_get (GTK_CONTAINER (tb->apps_box), dest_btn, "position", &dest_pos, NULL);

          GtkAllocation alloc;
          gtk_widget_get_allocation (dest_btn, &alloc);

          GList *children = gtk_container_get_children (GTK_CONTAINER (tb->apps_box));
          gint count = (gint) g_list_length (children);
          g_list_free (children);

          gint target_pos = dest_pos;
          if (src_pos < dest_pos)
            target_pos = (x < alloc.width / 2) ? (dest_pos - 1) : dest_pos;
          else if (src_pos > dest_pos)
            target_pos = (x >= alloc.width / 2) ? (dest_pos + 1) : dest_pos;

          if (dest_pos == count - 1 && x >= alloc.width / 2)
            target_pos = -1;
          else if (target_pos < 0)
            target_pos = 0;

          gtk_box_reorder_child (GTK_BOX (tb->apps_box), src_btn, target_pos);
          gtk_drag_finish (ctx, TRUE, FALSE, time_stamp);
          return;
        }
    }
  gtk_drag_finish (ctx, FALSE, FALSE, time_stamp);
}

static void
on_apps_box_drag_data_received (GtkWidget *box, GdkDragContext *ctx, gint x, gint y,
                                GtkSelectionData *data, guint info, guint time_stamp, gpointer user_data)
{
  Taskbar *tb = user_data;
  (void) y;
  (void) info;

  if (data != NULL && gtk_selection_data_get_length (data) == sizeof (GtkWidget *))
    {
      GtkWidget *src_btn = NULL;
      memcpy (&src_btn, gtk_selection_data_get_data (data), sizeof (src_btn));
      if (src_btn != NULL)
        {
          gint bx = 0, by = 0;
          gtk_widget_translate_coordinates (box, tb->apps_box, x, 0, &bx, &by);

          GtkAllocation apps_alloc;
          gtk_widget_get_allocation (tb->apps_box, &apps_alloc);

          if (bx <= 0)
            gtk_box_reorder_child (GTK_BOX (tb->apps_box), src_btn, 0);
          else if (bx >= apps_alloc.width)
            gtk_box_reorder_child (GTK_BOX (tb->apps_box), src_btn, -1);
          else
            gtk_box_reorder_child (GTK_BOX (tb->apps_box), src_btn, -1);

          gtk_drag_finish (ctx, TRUE, FALSE, time_stamp);
          return;
        }
    }
  gtk_drag_finish (ctx, FALSE, FALSE, time_stamp);
}

static void
attach_dnd (GtkWidget *btn, Taskbar *tb, GdkPixbuf *pix)
{
  if (pix != NULL)
    g_object_set_data_full (G_OBJECT (btn), "drag-pixbuf", g_object_ref (pix), g_object_unref);

  gtk_drag_source_set (btn, GDK_BUTTON1_MASK, dnd_targets, 1, GDK_ACTION_MOVE);
  gtk_drag_dest_set (btn, GTK_DEST_DEFAULT_ALL, dnd_targets, 1, GDK_ACTION_MOVE);
  g_signal_connect (btn, "drag-begin", G_CALLBACK (on_drag_begin), tb);
  g_signal_connect (btn, "drag-data-get", G_CALLBACK (on_drag_data_get), tb);
  g_signal_connect (btn, "drag-data-received", G_CALLBACK (on_drag_data_received), tb);
}

/* ---------- Helper to render GIcon to scaled GdkPixbuf ---------- */
static GdkPixbuf *
pixbuf_from_gicon (GIcon *gicon, gint size)
{
  if (gicon == NULL)
    return NULL;
  GtkIconTheme *theme = gtk_icon_theme_get_default ();
  GtkIconInfo *info = gtk_icon_theme_lookup_by_gicon (theme, gicon, size, GTK_ICON_LOOKUP_FORCE_SIZE);
  if (info == NULL)
    return NULL;
  GdkPixbuf *pix = gtk_icon_info_load_icon (info, NULL);
  g_object_unref (info);
  return pix;
}

/* ---------- Taskbar Pinned & Running Buttons ---------- */
static void
on_ctx_launch (GtkMenuItem *item, gpointer user_data)
{
  (void) item;
  const gchar *id = user_data;
  GAppInfo *info = find_app_info_by_id (id);
  if (info != NULL)
    {
      g_app_info_launch (info, NULL, NULL, NULL);
      g_object_unref (info);
    }
}

static void
on_ctx_pin_toggle (GtkMenuItem *item, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (item), "taskbar");
  const gchar *id = user_data;
  if (is_app_pinned (tb, id))
    unpin_app_id (tb, id);
  else
    pin_app_id (tb, id);
}

static void
on_ctx_minimize_restore (GtkMenuItem *item, gpointer user_data)
{
  (void) item;
  WnckWindow *win = WNCK_WINDOW (user_data);
  if (wnck_window_is_minimized (win))
    wnck_window_activate (win, gtk_get_current_event_time ());
  else
    wnck_window_minimize (win);
}

static void
on_ctx_close_win (GtkMenuItem *item, gpointer user_data)
{
  (void) item;
  wnck_window_close (WNCK_WINDOW (user_data), gtk_get_current_event_time ());
}

static void
popup_taskbar_context_menu (Taskbar *tb, GtkWidget *btn, GdkEventButton *ev,
                            const gchar *desktop_id, WnckWindow *win)
{
  (void) btn;
  GtkWidget *menu = gtk_menu_new ();

  if (desktop_id != NULL)
    {
      GtkWidget *launch_item = gtk_menu_item_new_with_label (win ? "New window" : "Open");
      g_signal_connect_data (launch_item, "activate", G_CALLBACK (on_ctx_launch),
                             g_strdup (desktop_id), free_str_notify, 0);
      gtk_menu_shell_append (GTK_MENU_SHELL (menu), launch_item);

      gboolean pinned = is_app_pinned (tb, desktop_id);
      GtkWidget *pin_item = gtk_menu_item_new_with_label (pinned ? "Unpin from taskbar" : "Pin to taskbar");
      g_object_set_data (G_OBJECT (pin_item), "taskbar", tb);
      g_signal_connect_data (pin_item, "activate", G_CALLBACK (on_ctx_pin_toggle),
                             g_strdup (desktop_id), free_str_notify, 0);
      gtk_menu_shell_append (GTK_MENU_SHELL (menu), pin_item);
    }

  if (win != NULL)
    {
      if (desktop_id != NULL)
        gtk_menu_shell_append (GTK_MENU_SHELL (menu), gtk_separator_menu_item_new ());

      GtkWidget *min_item = gtk_menu_item_new_with_label (
          wnck_window_is_minimized (win) ? "Restore" : "Minimize");
      g_signal_connect (min_item, "activate", G_CALLBACK (on_ctx_minimize_restore), win);
      gtk_menu_shell_append (GTK_MENU_SHELL (menu), min_item);

      GtkWidget *close_item = gtk_menu_item_new_with_label ("Close window");
      g_signal_connect (close_item, "activate", G_CALLBACK (on_ctx_close_win), win);
      gtk_menu_shell_append (GTK_MENU_SHELL (menu), close_item);
    }

  gtk_widget_show_all (menu);
  gtk_menu_popup_at_pointer (GTK_MENU (menu), (GdkEvent *) ev);
}

static gboolean
on_taskbar_btn_press (GtkWidget *btn, GdkEventButton *ev, gpointer user_data)
{
  if (ev->button != GDK_BUTTON_SECONDARY)
    return FALSE;
  Taskbar *tb = user_data;
  const gchar *desktop_id = g_object_get_data (G_OBJECT (btn), "desktop-id");
  WnckWindow *win = g_object_get_data (G_OBJECT (btn), "wnck-window");
  popup_taskbar_context_menu (tb, btn, ev, desktop_id, win);
  return TRUE;
}

static void
on_pinned_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  const gchar *id = user_data;
  GAppInfo *info = find_app_info_by_id (id);
  if (info != NULL)
    {
      g_app_info_launch (info, NULL, NULL, NULL);
      g_object_unref (info);
    }
}

static void
add_pinned_button (Taskbar *tb, const gchar *desktop_id)
{
  if (g_hash_table_contains (tb->pinned_buttons, desktop_id))
    return;
  GAppInfo *info = find_app_info_by_id (desktop_id);
  if (info == NULL)
    return;

  GtkWidget *btn = gtk_button_new ();
  gtk_style_context_add_class (gtk_widget_get_style_context (btn), "tb-btn");
  gtk_button_set_relief (GTK_BUTTON (btn), GTK_RELIEF_NONE);
  gtk_widget_set_tooltip_text (btn, g_app_info_get_name (info));

  GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_halign (vbox, GTK_ALIGN_CENTER);
  gtk_widget_set_valign (vbox, GTK_ALIGN_CENTER);

  GdkPixbuf *pix = pixbuf_from_gicon (g_app_info_get_icon (info), APP_ICON_SZ);
  GtkWidget *img;
  if (pix != NULL)
    img = gtk_image_new_from_pixbuf (pix);
  else
    {
      img = gtk_image_new_from_icon_name ("application-x-executable", GTK_ICON_SIZE_DND);
      gtk_image_set_pixel_size (GTK_IMAGE (img), APP_ICON_SZ);
    }
  gtk_box_pack_start (GTK_BOX (vbox), img, FALSE, FALSE, 0);

  GtkWidget *ind = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_style_context_add_class (gtk_widget_get_style_context (ind), "tb-app-indicator");
  gtk_widget_set_halign (ind, GTK_ALIGN_CENTER);
  gtk_box_pack_start (GTK_BOX (vbox), ind, FALSE, FALSE, 0);

  gtk_container_add (GTK_CONTAINER (btn), vbox);
  g_object_set_data_full (G_OBJECT (btn), "desktop-id", g_strdup (desktop_id), g_free);
  g_signal_connect_data (btn, "clicked", G_CALLBACK (on_pinned_clicked),
                         g_strdup (desktop_id), free_str_notify, 0);
  g_signal_connect (btn, "button-press-event", G_CALLBACK (on_taskbar_btn_press), tb);

  attach_dnd (btn, tb, pix);
  if (pix != NULL)
    g_object_unref (pix);
  g_object_unref (info);

  gtk_box_pack_start (GTK_BOX (tb->apps_box), btn, FALSE, FALSE, 2);
  gtk_box_reorder_child (GTK_BOX (tb->apps_box), btn, 0);
  gtk_widget_show_all (btn);
  g_hash_table_insert (tb->pinned_buttons, g_strdup (desktop_id), btn);
}

static void
pin_app_id (Taskbar *tb, const gchar *desktop_id)
{
  if (desktop_id == NULL || is_app_pinned (tb, desktop_id))
    return;
  g_ptr_array_add (tb->pinned_ids, g_strdup (desktop_id));
  save_pinned_ids (tb);
  add_pinned_button (tb, desktop_id);
}

static void
unpin_app_id (Taskbar *tb, const gchar *desktop_id)
{
  if (desktop_id == NULL)
    return;
  for (guint i = 0; i < tb->pinned_ids->len; i++)
    {
      if (g_strcmp0 (desktop_id, g_ptr_array_index (tb->pinned_ids, i)) == 0)
        {
          g_ptr_array_remove_index (tb->pinned_ids, i);
          save_pinned_ids (tb);
          break;
        }
    }
  GtkWidget *btn = g_hash_table_lookup (tb->pinned_buttons, desktop_id);
  if (btn != NULL)
    {
      gtk_widget_destroy (btn);
      g_hash_table_remove (tb->pinned_buttons, desktop_id);
    }
}

/* ---------- Running Windows ---------- */
static void
on_app_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  WnckWindow *win = WNCK_WINDOW (user_data);
  if (wnck_window_is_active (win) && !wnck_window_is_minimized (win))
    wnck_window_minimize (win);
  else
    wnck_window_activate (win, gtk_get_current_event_time ());
}

static void
update_active_highlight (Taskbar *tb)
{
  WnckWindow *active = wnck_screen_get_active_window (tb->screen);
  GHashTableIter iter;
  gpointer key, val;

  g_hash_table_iter_init (&iter, tb->app_buttons);
  while (g_hash_table_iter_next (&iter, &key, &val))
    {
      GtkStyleContext *ctx = gtk_widget_get_style_context (GTK_WIDGET (val));
      if (key == active)
        gtk_style_context_add_class (ctx, "active");
      else
        gtk_style_context_remove_class (ctx, "active");
    }
}

static gboolean
should_show_window (WnckWindow *win)
{
  if (wnck_window_is_skip_tasklist (win))
    return FALSE;
  return (wnck_window_get_window_type (win) == WNCK_WINDOW_NORMAL);
}

static void
sync_pinned_visibility (Taskbar *tb)
{
  GHashTableIter piter;
  gpointer pkey, pval;
  g_hash_table_iter_init (&piter, tb->pinned_buttons);
  while (g_hash_table_iter_next (&piter, &pkey, &pval))
    {
      const gchar *pid = (const gchar *) pkey;
      GtkWidget *pbtn = GTK_WIDGET (pval);
      gboolean running = FALSE;

      GHashTableIter aiter;
      gpointer akey, aval;
      g_hash_table_iter_init (&aiter, tb->app_buttons);
      while (g_hash_table_iter_next (&aiter, &akey, &aval))
        {
          GtkWidget *abtn = GTK_WIDGET (aval);
          const gchar *aid = g_object_get_data (G_OBJECT (abtn), "desktop-id");
          if (aid != NULL && g_strcmp0 (aid, pid) == 0)
            {
              running = TRUE;
              break;
            }
        }

      if (running)
        gtk_widget_hide (pbtn);
      else
        gtk_widget_show (pbtn);
    }
}

static void
on_window_opened (WnckScreen *screen, WnckWindow *win, gpointer user_data)
{
  (void) screen;
  Taskbar *tb = user_data;
  if (!should_show_window (win) || g_hash_table_contains (tb->app_buttons, win))
    return;

  GtkWidget *btn = gtk_button_new ();
  GtkStyleContext *ctx = gtk_widget_get_style_context (btn);
  gtk_style_context_add_class (ctx, "tb-btn");
  gtk_style_context_add_class (ctx, "running");
  gtk_button_set_relief (GTK_BUTTON (btn), GTK_RELIEF_NONE);
  gtk_widget_set_tooltip_text (btn, wnck_window_get_name (win));

  GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_halign (vbox, GTK_ALIGN_CENTER);
  gtk_widget_set_valign (vbox, GTK_ALIGN_CENTER);

  gchar *desktop_id = guess_desktop_id_for_window (win);
  GdkPixbuf *scaled = NULL;
  GtkWidget *img = NULL;

  /* Prefer the .desktop Icon= image (shows Chrome profile avatars automatically) */
  if (desktop_id != NULL)
    {
      GAppInfo *info = find_app_info_by_id (desktop_id);
      if (info != NULL)
        {
          GIcon *gicon = g_app_info_get_icon (info);
          if (gicon != NULL && G_IS_FILE_ICON (gicon))
            {
              GFile *file = g_file_icon_get_file (G_FILE_ICON (gicon));
              gchar *ipath = file ? g_file_get_path (file) : NULL;
              if (ipath != NULL)
                {
                  scaled = gdk_pixbuf_new_from_file_at_scale (ipath, APP_ICON_SZ, APP_ICON_SZ, TRUE, NULL);
                  g_free (ipath);
                }
            }
          if (scaled != NULL)
            img = gtk_image_new_from_pixbuf (scaled);
          else if (gicon != NULL)
            {
              img = gtk_image_new_from_gicon (gicon, GTK_ICON_SIZE_DND);
              gtk_image_set_pixel_size (GTK_IMAGE (img), APP_ICON_SZ);
            }
          g_object_unref (info);
        }
    }

  if (img == NULL)
    {
      GdkPixbuf *raw = wnck_window_get_icon (win);
      if (raw != NULL)
        {
          scaled = gdk_pixbuf_scale_simple (raw, APP_ICON_SZ, APP_ICON_SZ, GDK_INTERP_BILINEAR);
          img = gtk_image_new_from_pixbuf (scaled);
        }
      else
        {
          img = gtk_image_new_from_icon_name ("application-x-executable", GTK_ICON_SIZE_DND);
          gtk_image_set_pixel_size (GTK_IMAGE (img), APP_ICON_SZ);
        }
    }
  gtk_box_pack_start (GTK_BOX (vbox), img, FALSE, FALSE, 0);

  GtkWidget *ind = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_style_context_add_class (gtk_widget_get_style_context (ind), "tb-app-indicator");
  gtk_widget_set_halign (ind, GTK_ALIGN_CENTER);
  gtk_box_pack_start (GTK_BOX (vbox), ind, FALSE, FALSE, 0);

  gtk_container_add (GTK_CONTAINER (btn), vbox);
  g_object_set_data (G_OBJECT (btn), "wnck-window", win);
  if (desktop_id != NULL)
    g_object_set_data_full (G_OBJECT (btn), "desktop-id", desktop_id, g_free);

  g_signal_connect (btn, "clicked", G_CALLBACK (on_app_clicked), win);
  g_signal_connect (btn, "button-press-event", G_CALLBACK (on_taskbar_btn_press), tb);

  attach_dnd (btn, tb, scaled);
  if (scaled != NULL)
    g_object_unref (scaled);

  gtk_box_pack_start (GTK_BOX (tb->apps_box), btn, FALSE, FALSE, 2);
  gtk_widget_show_all (btn);
  g_hash_table_insert (tb->app_buttons, win, btn);
  sync_pinned_visibility (tb);
  update_active_highlight (tb);
}

static void
on_window_closed (WnckScreen *screen, WnckWindow *win, gpointer user_data)
{
  (void) screen;
  Taskbar *tb = user_data;
  GtkWidget *btn = g_hash_table_lookup (tb->app_buttons, win);
  if (btn != NULL)
    {
      gtk_widget_destroy (btn);
      g_hash_table_remove (tb->app_buttons, win);
      sync_pinned_visibility (tb);
    }
}

static void
on_active_window_changed (WnckScreen *screen, WnckWindow *prev, gpointer user_data)
{
  (void) screen;
  (void) prev;
  update_active_highlight ((Taskbar *) user_data);
}

/* ---------- Keyboard Layout Switcher ---------- */
static void
refresh_kbd_label (Taskbar *tb)
{
  gchar *out = NULL;
  if (g_spawn_command_line_sync ("setxkbmap -query", &out, NULL, NULL, NULL) && out != NULL)
    {
      gchar *pos = strstr (out, "layout:");
      if (pos != NULL)
        {
          pos += 7;
          while (*pos == ' ' || *pos == '\t')
            pos++;
          gchar *end = strpbrk (pos, ",\r\n ");
          gchar *code = (end != NULL) ? g_strndup (pos, (gsize) (end - pos)) : g_strdup (pos);
          gchar *upper = g_ascii_strup (code, -1);
          gtk_label_set_text (GTK_LABEL (tb->kbd_label), upper);
          g_free (upper);
          g_free (code);
        }
      g_free (out);
    }
}

static gboolean
on_kbd_win_focus_out (GtkWidget *widget, GdkEventFocus *event, gpointer user_data)
{
  (void) event;
  (void) user_data;
  gtk_widget_hide (widget);
  return FALSE;
}

static gboolean
on_kbd_win_key_press (GtkWidget *widget, GdkEventKey *event, gpointer user_data)
{
  (void) user_data;
  if (event->keyval == GDK_KEY_Escape)
    {
      gtk_widget_hide (widget);
      return TRUE;
    }
  return FALSE;
}

static void
on_kbd_layout_selected (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  const gchar *code = user_data;
  gchar *cmd = g_strdup_printf ("sh -c 'setxkbmap %s && xmodmap ~/.Xmodmap'", code);
  g_spawn_command_line_async (cmd, NULL);
  g_free (cmd);

  gchar *upper = g_ascii_strup (code, -1);
  gtk_label_set_text (GTK_LABEL (tb->kbd_label), upper);
  g_free (upper);

  if (tb != NULL && tb->kbd_win != NULL)
    gtk_widget_hide (tb->kbd_win);
}

static void
append_unique_layout_codes (GPtrArray *list, const gchar *csv)
{
  if (csv == NULL || csv[0] == '\0')
    return;
  gchar **parts = g_strsplit (csv, ",", -1);
  for (int i = 0; parts[i] != NULL; i++)
    {
      gchar *code = g_strstrip (parts[i]);
      if (code[0] == '\0')
        continue;
      gchar *lower = g_ascii_strdown (code, -1);
      gboolean exists = FALSE;
      for (guint j = 0; j < list->len; j++)
        {
          if (g_strcmp0 (g_ptr_array_index (list, j), lower) == 0)
            {
              exists = TRUE;
              break;
            }
        }
      if (!exists)
        g_ptr_array_add (list, lower);
      else
        g_free (lower);
    }
  g_strfreev (parts);
}

static GPtrArray *
get_available_layouts (void)
{
  GPtrArray *list = g_ptr_array_new_with_free_func (g_free);
  gchar *out = NULL;

  /* 1. Xfce configured layouts (automatically picks up newly added languages) */
  if (g_spawn_command_line_sync ("xfconf-query -c keyboard-layout -p /Default/XkbLayout", &out, NULL, NULL, NULL) && out != NULL)
    {
      g_strstrip (out);
      append_unique_layout_codes (list, out);
      g_free (out);
      out = NULL;
    }

  /* 2. Active X11 layouts from setxkbmap */
  if (g_spawn_command_line_sync ("setxkbmap -query", &out, NULL, NULL, NULL) && out != NULL)
    {
      gchar *pos = strstr (out, "layout:");
      if (pos != NULL)
        {
          pos += 7;
          while (*pos == ' ' || *pos == '\t')
            pos++;
          gchar *end = strpbrk (pos, "\r\n");
          gchar *line = (end != NULL) ? g_strndup (pos, (gsize) (end - pos)) : g_strdup (pos);
          append_unique_layout_codes (list, line);
          g_free (line);
        }
      g_free (out);
    }

  if (list->len == 0)
    g_ptr_array_add (list, g_strdup ("us"));
  return list;
}

static void
on_kbd_btn_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;

  if (tb->start_menu != NULL)
    gtk_widget_hide (tb->start_menu);
  if (tb->notif_win != NULL)
    gtk_widget_hide (tb->notif_win);

  if (tb->kbd_win != NULL && gtk_widget_get_visible (tb->kbd_win))
    {
      gtk_widget_hide (tb->kbd_win);
      return;
    }

  if (tb->kbd_win == NULL)
    {
      tb->kbd_win = gtk_window_new (GTK_WINDOW_TOPLEVEL);
      gtk_style_context_add_class (gtk_widget_get_style_context (tb->kbd_win), "kbd-menu-window");
      gtk_window_set_decorated (GTK_WINDOW (tb->kbd_win), FALSE);
      gtk_window_set_skip_taskbar_hint (GTK_WINDOW (tb->kbd_win), TRUE);
      gtk_window_set_skip_pager_hint (GTK_WINDOW (tb->kbd_win), TRUE);
      gtk_window_set_keep_above (GTK_WINDOW (tb->kbd_win), TRUE);
      gtk_window_set_type_hint (GTK_WINDOW (tb->kbd_win), GDK_WINDOW_TYPE_HINT_DIALOG);

      GdkScreen *gs = gtk_widget_get_screen (tb->kbd_win);
      GdkVisual *vis = gdk_screen_get_rgba_visual (gs);
      if (vis != NULL)
        gtk_widget_set_visual (tb->kbd_win, vis);
      gtk_widget_set_app_paintable (tb->kbd_win, TRUE);

      g_signal_connect (tb->kbd_win, "focus-out-event", G_CALLBACK (on_kbd_win_focus_out), tb);
      g_signal_connect (tb->kbd_win, "key-press-event", G_CALLBACK (on_kbd_win_key_press), tb);
    }

  /* Rebuild menu contents dynamically on every click */
  GtkWidget *old_child = gtk_bin_get_child (GTK_BIN (tb->kbd_win));
  if (old_child != NULL)
    gtk_widget_destroy (old_child);

  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  gtk_style_context_add_class (gtk_widget_get_style_context (box), "kbd-menu-outer");

  GPtrArray *layouts = get_available_layouts ();
  for (guint i = 0; i < layouts->len; i++)
    {
      const gchar *code = g_ptr_array_index (layouts, i);
      gchar *upper = g_ascii_strup (code, -1);
      GtkWidget *item = gtk_button_new_with_label (upper);
      g_free (upper);

      gtk_style_context_add_class (gtk_widget_get_style_context (item), "power-menu-item");
      gtk_button_set_relief (GTK_BUTTON (item), GTK_RELIEF_NONE);
      gtk_label_set_xalign (GTK_LABEL (gtk_bin_get_child (GTK_BIN (item))), 0.0);
      g_object_set_data (G_OBJECT (item), "taskbar", tb);
      g_signal_connect_data (item, "clicked", G_CALLBACK (on_kbd_layout_selected),
                             g_strdup (code), free_str_notify, 0);
      gtk_box_pack_start (GTK_BOX (box), item, FALSE, FALSE, 0);
    }
  g_ptr_array_unref (layouts);

  gtk_container_add (GTK_CONTAINER (tb->kbd_win), box);
  gtk_widget_show_all (tb->kbd_win);

  GtkRequisition req;
  gtk_widget_get_preferred_size (tb->kbd_win, NULL, &req);

  gint win_x = 0, win_y = 0, btn_x = 0, btn_y = 0;
  gtk_window_get_position (GTK_WINDOW (tb->window), &win_x, &win_y);
  gtk_widget_translate_coordinates (tb->kbd_btn, tb->window, 0, 0, &btn_x, &btn_y);

  gint kx = win_x + btn_x - (req.width / 2) + 20;
  gint ky = win_y - req.height - 10;
  if (kx < 8)
    kx = 8;

  gtk_window_move (GTK_WINDOW (tb->kbd_win), kx, ky);
  gtk_window_present (GTK_WINDOW (tb->kbd_win));
}

static GtkWidget *
build_kbd_button (Taskbar *tb)
{
  GtkWidget *btn = gtk_button_new ();
  tb->kbd_btn = btn;
  gtk_style_context_add_class (gtk_widget_get_style_context (btn), "tb-btn");
  gtk_style_context_add_class (gtk_widget_get_style_context (btn), "tb-kbd-btn");
  gtk_widget_set_tooltip_text (btn, "Keyboard layout");
  gtk_button_set_relief (GTK_BUTTON (btn), GTK_RELIEF_NONE);

  tb->kbd_label = gtk_label_new ("US");
  gtk_container_add (GTK_CONTAINER (btn), tb->kbd_label);
  refresh_kbd_label (tb);

  g_signal_connect (btn, "clicked", G_CALLBACK (on_kbd_btn_clicked), tb);
  return btn;
}

/* ---------- Notification + Calendar Flyout (Clock Click) ---------- */
static void
clear_container (GtkWidget *container)
{
  GList *children = gtk_container_get_children (GTK_CONTAINER (container));
  for (GList *c = children; c != NULL; c = c->next)
    gtk_widget_destroy (GTK_WIDGET (c->data));
  g_list_free (children);
}

static void
add_notif_card (GtkWidget *list, const gchar *summary, const gchar *body)
{
  GtkWidget *card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  gtk_style_context_add_class (gtk_widget_get_style_context (card), "notif-card");

  GtkWidget *s_lbl = gtk_label_new (summary && summary[0] ? summary : "Notification");
  gtk_style_context_add_class (gtk_widget_get_style_context (s_lbl), "notif-summary");
  gtk_label_set_xalign (GTK_LABEL (s_lbl), 0.0);
  gtk_label_set_line_wrap (GTK_LABEL (s_lbl), TRUE);
  gtk_label_set_max_width_chars (GTK_LABEL (s_lbl), 38);
  gtk_box_pack_start (GTK_BOX (card), s_lbl, FALSE, FALSE, 0);

  if (body && body[0])
    {
      GtkWidget *b_lbl = gtk_label_new (body);
      gtk_style_context_add_class (gtk_widget_get_style_context (b_lbl), "notif-body");
      gtk_label_set_xalign (GTK_LABEL (b_lbl), 0.0);
      gtk_label_set_line_wrap (GTK_LABEL (b_lbl), TRUE);
      gtk_label_set_max_width_chars (GTK_LABEL (b_lbl), 38);
      gtk_box_pack_start (GTK_BOX (card), b_lbl, FALSE, FALSE, 0);
    }

  gtk_box_pack_start (GTK_BOX (list), card, FALSE, FALSE, 2);
}

static void
populate_notifications (Taskbar *tb)
{
  clear_container (tb->notif_list);
  int count = 0;

  /* 1. Try xfce4-notifyd SQLite log via sqlite3 CLI if present */
  gchar *sqlite_path = g_build_filename (g_get_user_cache_dir (), "xfce4/notifyd/log.sqlite", NULL);
  if (g_file_test (sqlite_path, G_FILE_TEST_EXISTS))
    {
      gchar *cmd = g_strdup_printf (
          "sqlite3 -separator '|' '%s' \"SELECT summary, body FROM notifications ORDER BY timestamp DESC LIMIT 12;\"",
          sqlite_path);
      gchar *out = NULL;
      if (g_spawn_command_line_sync (cmd, &out, NULL, NULL, NULL) && out != NULL)
        {
          gchar **lines = g_strsplit (out, "\n", -1);
          for (int i = 0; lines[i] != NULL; i++)
            {
              gchar *line = g_strstrip (lines[i]);
              if (line[0] == '\0')
                continue;
              gchar **parts = g_strsplit (line, "|", 2);
              add_notif_card (tb->notif_list, parts[0], parts[1] ? parts[1] : "");
              g_strfreev (parts);
              count++;
            }
          g_strfreev (lines);
          g_free (out);
        }
      g_free (cmd);
    }
  g_free (sqlite_path);

  /* 2. Fallback: xfce4-notifyd keyfile log (~/.cache/xfce4/notifyd/log) */
  if (count == 0)
    {
      gchar *log_path = g_build_filename (g_get_user_cache_dir (), "xfce4/notifyd/log", NULL);
      if (g_file_test (log_path, G_FILE_TEST_EXISTS))
        {
          GKeyFile *kf = g_key_file_new ();
          if (g_key_file_load_from_file (kf, log_path, G_KEY_FILE_NONE, NULL))
            {
              gsize n = 0;
              gchar **groups = g_key_file_get_groups (kf, &n);
              for (gint i = (gint) n - 1; i >= 0 && count < 12; i--)
                {
                  gchar *sum = g_key_file_get_string (kf, groups[i], "summary", NULL);
                  gchar *body = g_key_file_get_string (kf, groups[i], "body", NULL);
                  add_notif_card (tb->notif_list, sum, body);
                  g_free (sum);
                  g_free (body);
                  count++;
                }
              g_strfreev (groups);
            }
          g_key_file_free (kf);
        }
      g_free (log_path);
    }

  if (count == 0)
    {
      GtkWidget *empty = gtk_label_new ("No new notifications");
      gtk_style_context_add_class (gtk_widget_get_style_context (empty), "notif-empty");
      gtk_box_pack_start (GTK_BOX (tb->notif_list), empty, FALSE, FALSE, 0);
    }

  gtk_widget_show_all (tb->notif_list);
}

static void
on_clear_notifs_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  gchar *sqlite_path = g_build_filename (g_get_user_cache_dir (), "xfce4/notifyd/log.sqlite", NULL);
  if (g_file_test (sqlite_path, G_FILE_TEST_EXISTS))
    {
      gchar *cmd = g_strdup_printf ("sqlite3 '%s' 'DELETE FROM notifications;'", sqlite_path);
      g_spawn_command_line_sync (cmd, NULL, NULL, NULL, NULL);
      g_free (cmd);
    }
  g_free (sqlite_path);

  gchar *log_path = g_build_filename (g_get_user_cache_dir (), "xfce4/notifyd/log", NULL);
  if (g_file_test (log_path, G_FILE_TEST_EXISTS))
    g_file_set_contents (log_path, "", 0, NULL);
  g_free (log_path);

  populate_notifications (tb);
}

static gboolean
on_dnd_toggled (GtkSwitch *sw, gboolean state, gpointer user_data)
{
  (void) sw;
  (void) user_data;
  gchar *cmd = g_strdup_printf ("xfconf-query -c xfce4-notifyd -p /do-not-disturb -n -t bool -s %s",
                                state ? "true" : "false");
  g_spawn_command_line_async (cmd, NULL);
  g_free (cmd);
  return FALSE;
}

static gboolean
on_popup_focus_out (GtkWidget *widget, GdkEventFocus *event, gpointer user_data)
{
  (void) event;
  Taskbar *tb = user_data;
  if (widget == tb->start_menu && tb->power_popover && gtk_widget_get_visible (tb->power_popover))
    return FALSE;
  gtk_widget_hide (widget);
  return FALSE;
}

static gboolean
on_popup_key_press (GtkWidget *widget, GdkEventKey *event, gpointer user_data)
{
  (void) user_data;
  if (event->keyval == GDK_KEY_Escape)
    {
      gtk_widget_hide (widget);
      return TRUE;
    }
  return FALSE;
}

static void
build_notif_cal_window (Taskbar *tb)
{
  tb->notif_win = gtk_window_new (GTK_WINDOW_TOPLEVEL);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->notif_win), "notif-cal-window");
  gtk_window_set_decorated (GTK_WINDOW (tb->notif_win), FALSE);
  gtk_window_set_skip_taskbar_hint (GTK_WINDOW (tb->notif_win), TRUE);
  gtk_window_set_skip_pager_hint (GTK_WINDOW (tb->notif_win), TRUE);
  gtk_window_set_keep_above (GTK_WINDOW (tb->notif_win), TRUE);
  gtk_window_set_type_hint (GTK_WINDOW (tb->notif_win), GDK_WINDOW_TYPE_HINT_DIALOG);
  gtk_window_set_default_size (GTK_WINDOW (tb->notif_win), NOTIF_WIDTH, NOTIF_HEIGHT);

  GdkScreen *gs = gtk_widget_get_screen (tb->notif_win);
  GdkVisual *vis = gdk_screen_get_rgba_visual (gs);
  if (vis != NULL)
    gtk_widget_set_visual (tb->notif_win, vis);
  gtk_widget_set_app_paintable (tb->notif_win, TRUE);

  GtkWidget *outer = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  gtk_style_context_add_class (gtk_widget_get_style_context (outer), "notif-cal-outer");
  gtk_container_add (GTK_CONTAINER (tb->notif_win), outer);

  /* Notifications header */
  GtkWidget *hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *title = gtk_label_new ("Notifications");
  gtk_style_context_add_class (gtk_widget_get_style_context (title), "start-section-title");
  GtkWidget *clear_btn = gtk_button_new_with_label ("Clear all");
  gtk_style_context_add_class (gtk_widget_get_style_context (clear_btn), "start-pill-btn");
  g_signal_connect (clear_btn, "clicked", G_CALLBACK (on_clear_notifs_clicked), tb);

  GtkWidget *dnd_lbl = gtk_label_new ("DND");
  gtk_style_context_add_class (gtk_widget_get_style_context (dnd_lbl), "start-rec-sub");
  tb->dnd_switch = gtk_switch_new ();
  g_signal_connect (tb->dnd_switch, "state-set", G_CALLBACK (on_dnd_toggled), tb);

  gtk_box_pack_start (GTK_BOX (hdr), title, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (hdr), clear_btn, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (hdr), tb->dnd_switch, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (hdr), dnd_lbl, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (outer), hdr, FALSE, FALSE, 0);

  /* Scrollable notification list */
  GtkWidget *scroll = gtk_scrolled_window_new (NULL, NULL);
  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_widget_set_size_request (scroll, -1, 190);
  tb->notif_list = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  gtk_container_add (GTK_CONTAINER (scroll), tb->notif_list);
  gtk_box_pack_start (GTK_BOX (outer), scroll, TRUE, TRUE, 0);

  /* Calendar */
  GtkWidget *cal = gtk_calendar_new ();
  gtk_style_context_add_class (gtk_widget_get_style_context (cal), "tb-calendar");
  gtk_box_pack_end (GTK_BOX (outer), cal, FALSE, FALSE, 0);

  g_signal_connect (tb->notif_win, "focus-out-event", G_CALLBACK (on_popup_focus_out), tb);
  g_signal_connect (tb->notif_win, "key-press-event", G_CALLBACK (on_popup_key_press), tb);
}

static void
on_clock_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  if (tb->notif_win == NULL)
    build_notif_cal_window (tb);

  if (gtk_widget_get_visible (tb->notif_win))
    {
      gtk_widget_hide (tb->notif_win);
      return;
    }

  if (tb->start_menu != NULL)
    gtk_widget_hide (tb->start_menu);

  populate_notifications (tb);

  GdkDisplay *display = gdk_display_get_default ();
  GdkMonitor *monitor = gdk_display_get_primary_monitor (display);
  if (monitor == NULL)
    monitor = gdk_display_get_monitor (display, 0);
  GdkRectangle geom;
  gdk_monitor_get_geometry (monitor, &geom);

  gint nx = geom.x + geom.width - NOTIF_WIDTH - SIDE_MARGIN;
  gint ny = geom.y + geom.height - BAR_HEIGHT - BOTTOM_GAP - NOTIF_HEIGHT - 10;

  gtk_window_move (GTK_WINDOW (tb->notif_win), nx, ny);
  gtk_widget_show_all (tb->notif_win);
  gtk_window_present (GTK_WINDOW (tb->notif_win));
}

/* ---------- Start Menu (Win11 layout) ---------- */
static gint
cmp_app_info (gconstpointer a, gconstpointer b)
{
  const gchar *na = g_app_info_get_name (G_APP_INFO (a));
  const gchar *nb = g_app_info_get_name (G_APP_INFO (b));
  return g_ascii_strcasecmp (na ? na : "", nb ? nb : "");
}

static void
on_launch_app_clicked (GtkButton *btn, gpointer user_data)
{
  GAppInfo *info = G_APP_INFO (user_data);
  Taskbar  *tb   = g_object_get_data (G_OBJECT (btn), "taskbar");
  g_app_info_launch (info, NULL, NULL, NULL);
  if (tb != NULL && tb->start_menu != NULL)
    gtk_widget_hide (tb->start_menu);
}

static gboolean
on_start_app_btn_press (GtkWidget *btn, GdkEventButton *ev, gpointer user_data)
{
  if (ev->button != GDK_BUTTON_SECONDARY)
    return FALSE;
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  const gchar *id = user_data;
  popup_taskbar_context_menu (tb, btn, ev, id, NULL);
  return TRUE;
}

static void
on_launch_uri_clicked (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  g_app_info_launch_default_for_uri ((gchar *) user_data, NULL, NULL);
  if (tb != NULL && tb->start_menu != NULL)
    gtk_widget_hide (tb->start_menu);
}

static gchar *
format_relative_time (time_t modified)
{
  time_t now = time (NULL);
  double diff = difftime (now, modified);
  if (diff < 60)
    return g_strdup ("Just now");
  if (diff < 3600)
    return g_strdup_printf ("%dm ago", (int) (diff / 60));
  if (diff < 86400)
    return g_strdup_printf ("%dh ago", (int) (diff / 3600));
  struct tm *tm = localtime (&modified);
  char buf[48];
  strftime (buf, sizeof (buf), "%b %d, %I:%M %p", tm);
  return g_strdup (buf);
}

static void
populate_pinned_grid (Taskbar *tb)
{
  clear_container (tb->pinned_grid);
  GList *apps = g_list_sort (g_app_info_get_all (), cmp_app_info);

  int col = 0, row = 0, count = 0;
  for (GList *l = apps; l != NULL && count < 18; l = l->next)
    {
      GAppInfo *info = G_APP_INFO (l->data);
      if (!g_app_info_should_show (info))
        continue;
      const gchar *name = g_app_info_get_name (info);
      const gchar *id = g_app_info_get_id (info);
      if (name == NULL)
        continue;

      GtkWidget *btn = gtk_button_new ();
      gtk_style_context_add_class (gtk_widget_get_style_context (btn), "start-tile-btn");
      gtk_button_set_relief (GTK_BUTTON (btn), GTK_RELIEF_NONE);
      gtk_widget_set_tooltip_text (btn, name);

      GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
      gtk_widget_set_halign (vbox, GTK_ALIGN_CENTER);

      GIcon *gicon = g_app_info_get_icon (info);
      GtkWidget *img = gicon
        ? gtk_image_new_from_gicon (gicon, GTK_ICON_SIZE_DIALOG)
        : gtk_image_new_from_icon_name ("application-x-executable", GTK_ICON_SIZE_DIALOG);
      gtk_image_set_pixel_size (GTK_IMAGE (img), 36);

      GtkWidget *lbl = gtk_label_new (name);
      gtk_style_context_add_class (gtk_widget_get_style_context (lbl), "start-tile-label");
      gtk_label_set_max_width_chars (GTK_LABEL (lbl), 11);
      gtk_label_set_ellipsize (GTK_LABEL (lbl), PANGO_ELLIPSIZE_END);
      gtk_label_set_justify (GTK_LABEL (lbl), GTK_JUSTIFY_CENTER);

      gtk_box_pack_start (GTK_BOX (vbox), img, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (vbox), lbl, FALSE, FALSE, 0);
      gtk_container_add (GTK_CONTAINER (btn), vbox);

      g_object_set_data (G_OBJECT (btn), "taskbar", tb);
      g_object_ref (info);
      g_signal_connect_data (btn, "clicked", G_CALLBACK (on_launch_app_clicked),
                             info, unref_obj_notify, 0);
      if (id != NULL)
        g_signal_connect_data (btn, "button-press-event", G_CALLBACK (on_start_app_btn_press),
                               g_strdup (id), free_str_notify, 0);

      gtk_grid_attach (GTK_GRID (tb->pinned_grid), btn, col, row, 1, 1);
      count++;
      if (++col >= 6) { col = 0; row++; }
    }

  g_list_free_full (apps, g_object_unref);
  gtk_widget_show_all (tb->pinned_grid);
}

static void
populate_recommended_grid (Taskbar *tb)
{
  clear_container (tb->rec_grid);
  GtkRecentManager *rm = gtk_recent_manager_get_default ();
  GList *items = gtk_recent_manager_get_items (rm);
  int col = 0, row = 0, count = 0;

  for (GList *l = items; l != NULL && count < 6; l = l->next)
    {
      GtkRecentInfo *ri = l->data;
      const gchar *name = gtk_recent_info_get_display_name (ri);
      const gchar *uri  = gtk_recent_info_get_uri (ri);
      if (name == NULL || uri == NULL)
        continue;

      GtkWidget *btn = gtk_button_new ();
      gtk_style_context_add_class (gtk_widget_get_style_context (btn), "start-rec-btn");
      gtk_button_set_relief (GTK_BUTTON (btn), GTK_RELIEF_NONE);
      gtk_widget_set_hexpand (btn, TRUE);

      GtkWidget *hbox = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
      GIcon *gicon = gtk_recent_info_get_gicon (ri);
      GtkWidget *img = gicon
        ? gtk_image_new_from_gicon (gicon, GTK_ICON_SIZE_DND)
        : gtk_image_new_from_icon_name ("text-x-generic", GTK_ICON_SIZE_DND);
      gtk_image_set_pixel_size (GTK_IMAGE (img), 28);
      if (gicon != NULL)
        g_object_unref (gicon);

      GtkWidget *tbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 1);
      GtkWidget *title = gtk_label_new (name);
      gtk_style_context_add_class (gtk_widget_get_style_context (title), "start-rec-title");
      gtk_label_set_xalign (GTK_LABEL (title), 0.0);
      gtk_label_set_ellipsize (GTK_LABEL (title), PANGO_ELLIPSIZE_END);
      gtk_label_set_max_width_chars (GTK_LABEL (title), 24);

      gchar *sub_txt = format_relative_time (gtk_recent_info_get_modified (ri));
      GtkWidget *sub = gtk_label_new (sub_txt);
      gtk_style_context_add_class (gtk_widget_get_style_context (sub), "start-rec-sub");
      gtk_label_set_xalign (GTK_LABEL (sub), 0.0);
      g_free (sub_txt);

      gtk_box_pack_start (GTK_BOX (tbox), title, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (tbox), sub, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (hbox), img, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (hbox), tbox, TRUE, TRUE, 0);
      gtk_container_add (GTK_CONTAINER (btn), hbox);

      g_object_set_data (G_OBJECT (btn), "taskbar", tb);
      g_signal_connect_data (btn, "clicked", G_CALLBACK (on_launch_uri_clicked),
                             g_strdup (uri), free_str_notify, 0);

      gtk_grid_attach (GTK_GRID (tb->rec_grid), btn, col, row, 1, 1);
      count++;
      if (++col >= 2) { col = 0; row++; }
    }

  for (GList *l = items; l != NULL; l = l->next)
    gtk_recent_info_unref (l->data);
  g_list_free (items);

  if (count == 0)
    {
      GtkWidget *lbl = gtk_label_new ("Recently opened files will appear here.");
      gtk_style_context_add_class (gtk_widget_get_style_context (lbl), "start-rec-sub");
      gtk_label_set_xalign (GTK_LABEL (lbl), 0.0);
      gtk_grid_attach (GTK_GRID (tb->rec_grid), lbl, 0, 0, 2, 1);
    }

  gtk_widget_show_all (tb->rec_grid);
}

static void select_search_row (Taskbar *tb, gint idx);

static void
populate_all_apps (Taskbar *tb, const gchar *filter)
{
  clear_container (tb->all_apps_list);
  gchar *q = filter ? g_utf8_strdown (filter, -1) : g_strdup ("");
  GList *apps = g_list_sort (g_app_info_get_all (), cmp_app_info);

  for (GList *l = apps; l != NULL; l = l->next)
    {
      GAppInfo *info = G_APP_INFO (l->data);
      if (!g_app_info_should_show (info))
        continue;
      const gchar *name = g_app_info_get_name (info);
      const gchar *id = g_app_info_get_id (info);
      if (name == NULL)
        continue;

      if (q[0] != '\0')
        {
          gchar *lname = g_utf8_strdown (name, -1);
          gboolean match = (strstr (lname, q) != NULL);
          g_free (lname);
          if (!match)
            continue;
        }

      GtkWidget *row = gtk_button_new ();
      gtk_style_context_add_class (gtk_widget_get_style_context (row), "start-app-row");
      gtk_button_set_relief (GTK_BUTTON (row), GTK_RELIEF_NONE);

      GtkWidget *hbox = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
      GIcon *gicon = g_app_info_get_icon (info);
      GtkWidget *img = gicon
        ? gtk_image_new_from_gicon (gicon, GTK_ICON_SIZE_DND)
        : gtk_image_new_from_icon_name ("application-x-executable", GTK_ICON_SIZE_DND);
      gtk_image_set_pixel_size (GTK_IMAGE (img), 24);

      GtkWidget *lbl = gtk_label_new (name);
      gtk_label_set_xalign (GTK_LABEL (lbl), 0.0);
      gtk_label_set_ellipsize (GTK_LABEL (lbl), PANGO_ELLIPSIZE_END);

      gtk_box_pack_start (GTK_BOX (hbox), img, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (hbox), lbl, TRUE, TRUE, 0);
      gtk_container_add (GTK_CONTAINER (row), hbox);

      g_object_set_data (G_OBJECT (row), "taskbar", tb);
      g_object_ref (info);
      g_signal_connect_data (row, "clicked", G_CALLBACK (on_launch_app_clicked),
                             info, unref_obj_notify, 0);
      if (id != NULL)
        g_signal_connect_data (row, "button-press-event", G_CALLBACK (on_start_app_btn_press),
                               g_strdup (id), free_str_notify, 0);

      gtk_box_pack_start (GTK_BOX (tb->all_apps_list), row, FALSE, FALSE, 1);
    }

  g_list_free_full (apps, g_object_unref);
  g_free (q);
  gtk_widget_show_all (tb->all_apps_list);
  select_search_row (tb, 0);
}

static void
select_search_row (Taskbar *tb, gint idx)
{
  GList *children = gtk_container_get_children (GTK_CONTAINER (tb->all_apps_list));
  gint len = g_list_length (children);
  if (len == 0)
    {
      tb->search_sel_idx = -1;
      g_list_free (children);
      return;
    }

  if (idx < 0) idx = 0;
  if (idx >= len) idx = len - 1;
  tb->search_sel_idx = idx;

  gint i = 0;
  for (GList *l = children; l != NULL; l = l->next, i++)
    {
      GtkStyleContext *ctx = gtk_widget_get_style_context (GTK_WIDGET (l->data));
      if (i == idx)
        gtk_style_context_add_class (ctx, "selected");
      else
        gtk_style_context_remove_class (ctx, "selected");
    }
  g_list_free (children);
}

static void
on_start_search_activate (GtkEntry *entry, gpointer user_data)
{
  (void) entry;
  Taskbar *tb = user_data;
  if (g_strcmp0 (gtk_stack_get_visible_child_name (GTK_STACK (tb->start_stack)), "all") != 0)
    return;

  GList *children = gtk_container_get_children (GTK_CONTAINER (tb->all_apps_list));
  GtkWidget *target = g_list_nth_data (children, tb->search_sel_idx >= 0 ? tb->search_sel_idx : 0);
  g_list_free (children);

  if (target != NULL && GTK_IS_BUTTON (target))
    gtk_button_clicked (GTK_BUTTON (target));
}

static gboolean
on_start_search_key_press (GtkWidget *widget, GdkEventKey *event, gpointer user_data)
{
  (void) widget;
  Taskbar *tb = user_data;

  if (event->keyval == GDK_KEY_Down || event->keyval == GDK_KEY_KP_Down)
    {
      if (g_strcmp0 (gtk_stack_get_visible_child_name (GTK_STACK (tb->start_stack)), "all") != 0)
        {
          populate_all_apps (tb, gtk_entry_get_text (GTK_ENTRY (tb->start_search)));
          gtk_stack_set_visible_child_name (GTK_STACK (tb->start_stack), "all");
          return TRUE;
        }
      select_search_row (tb, tb->search_sel_idx + 1);
      return TRUE;
    }

  if (event->keyval == GDK_KEY_Up || event->keyval == GDK_KEY_KP_Up)
    {
      if (g_strcmp0 (gtk_stack_get_visible_child_name (GTK_STACK (tb->start_stack)), "all") == 0)
        {
          select_search_row (tb, tb->search_sel_idx - 1);
          return TRUE;
        }
    }

  return FALSE;
}

static void
on_show_all_apps_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  populate_all_apps (tb, gtk_entry_get_text (GTK_ENTRY (tb->start_search)));
  gtk_stack_set_visible_child_name (GTK_STACK (tb->start_stack), "all");
}

static void
on_back_to_home_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  gtk_entry_set_text (GTK_ENTRY (tb->start_search), "");
  gtk_stack_set_visible_child_name (GTK_STACK (tb->start_stack), "home");
}

static void
on_start_search_changed (GtkEditable *editable, gpointer user_data)
{
  Taskbar *tb = user_data;
  const gchar *txt = gtk_entry_get_text (GTK_ENTRY (editable));
  if (txt && txt[0] != '\0')
    {
      populate_all_apps (tb, txt);
      gtk_stack_set_visible_child_name (GTK_STACK (tb->start_stack), "all");
    }
  else
    {
      gtk_stack_set_visible_child_name (GTK_STACK (tb->start_stack), "home");
    }
}

static void
on_power_action (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  if (tb && tb->power_popover)
    gtk_popover_popdown (GTK_POPOVER (tb->power_popover));
  if (tb && tb->start_menu)
    gtk_widget_hide (tb->start_menu);
  g_spawn_command_line_async ((const gchar *) user_data, NULL);
}

static GtkWidget *
make_power_item (Taskbar *tb, const gchar *icon, const gchar *label, const gchar *cmd, gboolean danger)
{
  GtkWidget *btn = gtk_button_new ();
  GtkStyleContext *ctx = gtk_widget_get_style_context (btn);
  gtk_style_context_add_class (ctx, "power-menu-item");
  if (danger)
    gtk_style_context_add_class (ctx, "danger");
  gtk_button_set_relief (GTK_BUTTON (btn), GTK_RELIEF_NONE);

  GtkWidget *hbox = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
  GtkWidget *img = gtk_image_new_from_icon_name (icon, GTK_ICON_SIZE_MENU);
  gtk_image_set_pixel_size (GTK_IMAGE (img), 16);
  GtkWidget *lbl = gtk_label_new (label);
  gtk_label_set_xalign (GTK_LABEL (lbl), 0.0);

  gtk_box_pack_start (GTK_BOX (hbox), img, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (hbox), lbl, TRUE, TRUE, 0);
  gtk_container_add (GTK_CONTAINER (btn), hbox);

  g_object_set_data (G_OBJECT (btn), "taskbar", tb);
  g_signal_connect (btn, "clicked", G_CALLBACK (on_power_action), (gpointer) cmd);
  return btn;
}

static void
build_start_menu (Taskbar *tb)
{
  tb->start_menu = gtk_window_new (GTK_WINDOW_TOPLEVEL);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->start_menu), "start-menu-window");
  gtk_window_set_decorated (GTK_WINDOW (tb->start_menu), FALSE);
  gtk_window_set_skip_taskbar_hint (GTK_WINDOW (tb->start_menu), TRUE);
  gtk_window_set_skip_pager_hint (GTK_WINDOW (tb->start_menu), TRUE);
  gtk_window_set_keep_above (GTK_WINDOW (tb->start_menu), TRUE);
  gtk_window_set_type_hint (GTK_WINDOW (tb->start_menu), GDK_WINDOW_TYPE_HINT_DIALOG);
  gtk_window_set_default_size (GTK_WINDOW (tb->start_menu), MENU_WIDTH, MENU_HEIGHT);

  GdkScreen *gs = gtk_widget_get_screen (tb->start_menu);
  GdkVisual *vis = gdk_screen_get_rgba_visual (gs);
  if (vis != NULL)
    gtk_widget_set_visual (tb->start_menu, vis);
  gtk_widget_set_app_paintable (tb->start_menu, TRUE);

  GtkWidget *outer = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_style_context_add_class (gtk_widget_get_style_context (outer), "start-menu-outer");
  gtk_container_add (GTK_CONTAINER (tb->start_menu), outer);

  GtkWidget *body = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_style_context_add_class (gtk_widget_get_style_context (body), "start-menu-body");
  gtk_box_pack_start (GTK_BOX (outer), body, TRUE, TRUE, 0);

  tb->start_search = gtk_search_entry_new ();
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->start_search), "start-search");
  gtk_entry_set_placeholder_text (GTK_ENTRY (tb->start_search), "Type here to search");
  g_signal_connect (tb->start_search, "search-changed", G_CALLBACK (on_start_search_changed), tb);
  g_signal_connect (tb->start_search, "activate", G_CALLBACK (on_start_search_activate), tb);
  g_signal_connect (tb->start_search, "key-press-event", G_CALLBACK (on_start_search_key_press), tb);
  gtk_box_pack_start (GTK_BOX (body), tb->start_search, FALSE, FALSE, 0);

  tb->start_stack = gtk_stack_new ();
  gtk_stack_set_transition_type (GTK_STACK (tb->start_stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
  gtk_stack_set_transition_duration (GTK_STACK (tb->start_stack), 160);
  gtk_box_pack_start (GTK_BOX (body), tb->start_stack, TRUE, TRUE, 0);

  GtkWidget *home_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 14);
  GtkWidget *pin_hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *pin_lbl = gtk_label_new ("Pinned");
  gtk_style_context_add_class (gtk_widget_get_style_context (pin_lbl), "start-section-title");
  GtkWidget *all_btn = gtk_button_new_with_label ("All apps  >");
  gtk_style_context_add_class (gtk_widget_get_style_context (all_btn), "start-pill-btn");
  g_signal_connect (all_btn, "clicked", G_CALLBACK (on_show_all_apps_clicked), tb);
  gtk_box_pack_start (GTK_BOX (pin_hdr), pin_lbl, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (pin_hdr), all_btn, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (home_box), pin_hdr, FALSE, FALSE, 0);

  tb->pinned_grid = gtk_grid_new ();
  gtk_grid_set_column_homogeneous (GTK_GRID (tb->pinned_grid), TRUE);
  gtk_grid_set_row_spacing (GTK_GRID (tb->pinned_grid), 8);
  gtk_grid_set_column_spacing (GTK_GRID (tb->pinned_grid), 4);
  gtk_box_pack_start (GTK_BOX (home_box), tb->pinned_grid, FALSE, FALSE, 0);

  GtkWidget *rec_hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_margin_top (rec_hdr, 8);
  GtkWidget *rec_lbl = gtk_label_new ("Recommended");
  gtk_style_context_add_class (gtk_widget_get_style_context (rec_lbl), "start-section-title");
  GtkWidget *more_btn = gtk_button_new_with_label ("More  >");
  gtk_style_context_add_class (gtk_widget_get_style_context (more_btn), "start-pill-btn");
  g_signal_connect (more_btn, "clicked", G_CALLBACK (on_show_all_apps_clicked), tb);
  gtk_box_pack_start (GTK_BOX (rec_hdr), rec_lbl, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (rec_hdr), more_btn, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (home_box), rec_hdr, FALSE, FALSE, 0);

  tb->rec_grid = gtk_grid_new ();
  gtk_grid_set_column_homogeneous (GTK_GRID (tb->rec_grid), TRUE);
  gtk_grid_set_row_spacing (GTK_GRID (tb->rec_grid), 6);
  gtk_grid_set_column_spacing (GTK_GRID (tb->rec_grid), 12);
  gtk_box_pack_start (GTK_BOX (home_box), tb->rec_grid, FALSE, FALSE, 0);

  gtk_stack_add_named (GTK_STACK (tb->start_stack), home_box, "home");

  GtkWidget *all_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  GtkWidget *all_hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget *all_lbl = gtk_label_new ("All apps");
  gtk_style_context_add_class (gtk_widget_get_style_context (all_lbl), "start-section-title");
  GtkWidget *back_btn = gtk_button_new_with_label ("<  Back");
  gtk_style_context_add_class (gtk_widget_get_style_context (back_btn), "start-pill-btn");
  g_signal_connect (back_btn, "clicked", G_CALLBACK (on_back_to_home_clicked), tb);
  gtk_box_pack_start (GTK_BOX (all_hdr), all_lbl, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (all_hdr), back_btn, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (all_box), all_hdr, FALSE, FALSE, 0);

  GtkWidget *scroll = gtk_scrolled_window_new (NULL, NULL);
  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  tb->all_apps_list = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  gtk_container_add (GTK_CONTAINER (scroll), tb->all_apps_list);
  gtk_box_pack_start (GTK_BOX (all_box), scroll, TRUE, TRUE, 0);

  gtk_stack_add_named (GTK_STACK (tb->start_stack), all_box, "all");

  GtkWidget *footer = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_style_context_add_class (gtk_widget_get_style_context (footer), "start-footer");

  GtkWidget *avatar = gtk_image_new_from_icon_name ("avatar-default-symbolic", GTK_ICON_SIZE_LARGE_TOOLBAR);
  gtk_image_set_pixel_size (GTK_IMAGE (avatar), 26);
  const gchar *uname = g_get_real_name ();
  if (uname == NULL || uname[0] == '\0' || g_strcmp0 (uname, "Unknown") == 0)
    uname = g_get_user_name ();
  GtkWidget *user_lbl = gtk_label_new (uname);
  gtk_style_context_add_class (gtk_widget_get_style_context (user_lbl), "start-user-label");

  gtk_box_pack_start (GTK_BOX (footer), avatar, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (footer), user_lbl, FALSE, FALSE, 0);

  GtkWidget *power_btn = gtk_menu_button_new ();
  gtk_style_context_add_class (gtk_widget_get_style_context (power_btn), "start-power-trigger");
  gtk_widget_set_tooltip_text (power_btn, "Power");
  gtk_button_set_relief (GTK_BUTTON (power_btn), GTK_RELIEF_NONE);
  gtk_menu_button_set_direction (GTK_MENU_BUTTON (power_btn), GTK_ARROW_UP);
  GtkWidget *p_icon = gtk_image_new_from_icon_name ("system-shutdown-symbolic", GTK_ICON_SIZE_BUTTON);
  gtk_image_set_pixel_size (GTK_IMAGE (p_icon), 18);
  gtk_container_add (GTK_CONTAINER (power_btn), p_icon);

  tb->power_popover = gtk_popover_new (power_btn);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->power_popover), "power-popover");
  gtk_popover_set_position (GTK_POPOVER (tb->power_popover), GTK_POS_TOP);

  GtkWidget *pop_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  gtk_box_pack_start (GTK_BOX (pop_box), make_power_item (tb, "system-lock-screen-symbolic", "Lock", "xflock4", FALSE), FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (pop_box), make_power_item (tb, "weather-clear-night-symbolic", "Sleep", "systemctl suspend", FALSE), FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (pop_box), make_power_item (tb, "system-log-out-symbolic", "Log out", "xfce4-session-logout --logout --fast", FALSE), FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (pop_box), make_power_item (tb, "system-reboot-symbolic", "Restart", "xfce4-session-logout --reboot --fast", FALSE), FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (pop_box), make_power_item (tb, "system-shutdown-symbolic", "Shut down", "xfce4-session-logout --halt --fast", TRUE), FALSE, FALSE, 0);
  gtk_widget_show_all (pop_box);
  gtk_container_add (GTK_CONTAINER (tb->power_popover), pop_box);
  gtk_menu_button_set_popover (GTK_MENU_BUTTON (power_btn), tb->power_popover);

  gtk_box_pack_end (GTK_BOX (footer), power_btn, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (outer), footer, FALSE, FALSE, 0);

  g_signal_connect (tb->start_menu, "focus-out-event", G_CALLBACK (on_popup_focus_out), tb);
  g_signal_connect (tb->start_menu, "key-press-event", G_CALLBACK (on_popup_key_press), tb);

  populate_pinned_grid (tb);
  populate_recommended_grid (tb);
  populate_all_apps (tb, "");
}

static void
show_start_menu (Taskbar *tb, const gchar *initial_query)
{
  if (tb->start_menu == NULL)
    build_start_menu (tb);

  if (tb->notif_win != NULL)
    gtk_widget_hide (tb->notif_win);

  populate_recommended_grid (tb);

  GdkDisplay *display = gdk_display_get_default ();
  GdkMonitor *monitor = gdk_display_get_primary_monitor (display);
  if (monitor == NULL)
    monitor = gdk_display_get_monitor (display, 0);
  GdkRectangle geom;
  gdk_monitor_get_geometry (monitor, &geom);

  gint mx = geom.x + (geom.width - MENU_WIDTH) / 2;
  gint my = geom.y + geom.height - BAR_HEIGHT - BOTTOM_GAP - MENU_HEIGHT - 10;

  gtk_window_move (GTK_WINDOW (tb->start_menu), mx, my);
  gtk_widget_show_all (tb->start_menu);
  gtk_window_present (GTK_WINDOW (tb->start_menu));

  if (initial_query && initial_query[0] != '\0')
    {
      gtk_entry_set_text (GTK_ENTRY (tb->start_search), initial_query);
      gtk_editable_set_position (GTK_EDITABLE (tb->start_search), -1);
      populate_all_apps (tb, initial_query);
      gtk_stack_set_visible_child_name (GTK_STACK (tb->start_stack), "all");
    }
  else
    {
      gtk_entry_set_text (GTK_ENTRY (tb->start_search), "");
      gtk_stack_set_visible_child_name (GTK_STACK (tb->start_stack), "home");
    }
  gtk_widget_grab_focus (tb->start_search);
}

static void
on_start_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  if (tb->start_menu != NULL && gtk_widget_get_visible (tb->start_menu))
    gtk_widget_hide (tb->start_menu);
  else
    show_start_menu (tb, NULL);
}

static void
on_qs_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  (void) user_data;
  g_spawn_command_line_async ("xfce4-panel --plugin-event=win11-quicksettings:toggle", NULL);
}


static gboolean
read_real_battery (gint *out_pct, gboolean *out_charging)
{
  *out_pct = -1;
  *out_charging = FALSE;

  GDir *dir = g_dir_open ("/sys/class/power_supply", 0, NULL);
  if (dir == NULL)
    return FALSE;

  const gchar *entry;
  gboolean found = FALSE;
  while ((entry = g_dir_read_name (dir)) != NULL)
    {
      gchar *base = g_build_filename ("/sys/class/power_supply", entry, NULL);
      gchar *type_path = g_build_filename (base, "type", NULL);
      gchar *type_str = NULL;
      gboolean is_bat = FALSE;
      if (g_file_get_contents (type_path, &type_str, NULL, NULL))
        {
          is_bat = (g_ascii_strcasecmp (g_strstrip (type_str), "Battery") == 0);
          g_free (type_str);
        }
      g_free (type_path);

      if (!is_bat)
        {
          g_free (base);
          continue;
        }

      gchar *now_s = NULL, *full_s = NULL, *cap_s = NULL, *stat_s = NULL;
      gint pct = -1;

      /* Prefer energy_now/energy_full, then charge_now/charge_full, then capacity */
      gchar *enow_p = g_build_filename (base, "energy_now", NULL);
      gchar *efull_p = g_build_filename (base, "energy_full", NULL);
      gchar *cnow_p = g_build_filename (base, "charge_now", NULL);
      gchar *cfull_p = g_build_filename (base, "charge_full", NULL);
      gchar *cap_p = g_build_filename (base, "capacity", NULL);
      gchar *stat_p = g_build_filename (base, "status", NULL);

      if (g_file_get_contents (enow_p, &now_s, NULL, NULL) &&
          g_file_get_contents (efull_p, &full_s, NULL, NULL))
        {
          double now_v = g_ascii_strtod (g_strstrip (now_s), NULL);
          double full_v = g_ascii_strtod (g_strstrip (full_s), NULL);
          if (full_v > 0)
            pct = (gint) ((now_v * 100.0 / full_v) + 0.5);
        }
      else if (g_file_get_contents (cnow_p, &now_s, NULL, NULL) &&
               g_file_get_contents (cfull_p, &full_s, NULL, NULL))
        {
          double now_v = g_ascii_strtod (g_strstrip (now_s), NULL);
          double full_v = g_ascii_strtod (g_strstrip (full_s), NULL);
          if (full_v > 0)
            pct = (gint) ((now_v * 100.0 / full_v) + 0.5);
        }
      else if (g_file_get_contents (cap_p, &cap_s, NULL, NULL))
        {
          pct = (gint) g_ascii_strtoll (g_strstrip (cap_s), NULL, 10);
        }

      if (g_file_get_contents (stat_p, &stat_s, NULL, NULL))
        {
          *out_charging = (g_strstr_len (stat_s, -1, "Charging") != NULL);
          g_free (stat_s);
        }

      g_free (now_s); g_free (full_s); g_free (cap_s);
      g_free (enow_p); g_free (efull_p);
      g_free (cnow_p); g_free (cfull_p);
      g_free (cap_p);  g_free (stat_p);
      g_free (base);

      if (pct >= 0)
        {
          if (pct > 100) pct = 100;
          *out_pct = pct;
          found = TRUE;
          break;
        }
    }

  g_dir_close (dir);
  return found;
}

static GdkPixbuf *
render_battery_pixbuf (gint pct, gboolean charging)
{
  const int w = 26, h = 16;
  cairo_surface_t *surf = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, w, h);
  cairo_t *cr = cairo_create (surf);

  /* Clear transparent */
  cairo_set_operator (cr, CAIRO_OPERATOR_CLEAR);
  cairo_paint (cr);
  cairo_set_operator (cr, CAIRO_OPERATOR_OVER);

  /* Outer body */
  double bx = 1.0, by = 2.0, bw = 20.0, bh = 12.0;
  cairo_set_line_width (cr, 1.5);
  cairo_set_source_rgba (cr, 0.95, 0.95, 0.95, 0.92);
  cairo_rectangle (cr, bx, by, bw, bh);
  cairo_stroke (cr);

  /* Positive terminal tip */
  cairo_rectangle (cr, bx + bw + 1.0, by + 3.5, 2.2, 5.0);
  cairo_fill (cr);

  /* Proportional real fill bar */
  if (pct >= 0)
    {
      double inner_max = bw - 4.0;
      double fill_w = inner_max * ((double) pct / 100.0);
      if (pct > 0 && fill_w < 1.5)
        fill_w = 1.5;

      if (charging)
        cairo_set_source_rgba (cr, 0.35, 0.85, 0.45, 0.95);
      else if (pct <= 15)
        cairo_set_source_rgba (cr, 0.95, 0.30, 0.30, 0.98);
      else if (pct <= 30)
        cairo_set_source_rgba (cr, 0.98, 0.72, 0.25, 0.98);
      else
        cairo_set_source_rgba (cr, 0.95, 0.95, 0.95, 0.92);

      cairo_rectangle (cr, bx + 2.0, by + 2.0, fill_w, bh - 4.0);
      cairo_fill (cr);
    }

  /* Charging bolt overlay */
  if (charging)
    {
      cairo_set_source_rgba (cr, 0.10, 0.12, 0.16, 0.90);
      cairo_move_to (cr, 12.0, 2.5);
      cairo_line_to (cr, 8.0, 8.5);
      cairo_line_to (cr, 11.0, 8.5);
      cairo_line_to (cr, 9.5, 13.5);
      cairo_line_to (cr, 14.5, 7.0);
      cairo_line_to (cr, 11.5, 7.0);
      cairo_close_path (cr);
      cairo_fill_preserve (cr);
      cairo_set_source_rgba (cr, 1.0, 0.98, 0.85, 0.95);
      cairo_set_line_width (cr, 0.8);
      cairo_stroke (cr);
    }

  cairo_destroy (cr);
  GdkPixbuf *pix = gdk_pixbuf_get_from_surface (surf, 0, 0, w, h);
  cairo_surface_destroy (surf);
  return pix;
}

static gboolean
update_qs_icons (gpointer user_data)
{
  Taskbar *tb = user_data;
  gchar *out = NULL;

  /* Wi-Fi state via nmcli */
  const gchar *wifi_icon = "network-wireless-offline-symbolic";
  if (g_spawn_command_line_sync ("nmcli -t -f TYPE,STATE dev", &out, NULL, NULL, NULL) && out != NULL)
    {
      if (strstr (out, "wifi:connected") != NULL)
        wifi_icon = "network-wireless-signal-good-symbolic";
      else if (strstr (out, "ethernet:connected") != NULL)
        wifi_icon = "network-wired-symbolic";
      g_free (out);
      out = NULL;
    }
  if (tb->qs_wifi_img != NULL)
    gtk_image_set_from_icon_name (GTK_IMAGE (tb->qs_wifi_img), wifi_icon, GTK_ICON_SIZE_BUTTON);

  /* Volume / mute state via pactl (falls back cleanly if unavailable) */
  const gchar *vol_icon = "audio-volume-high-symbolic";
  if (g_spawn_command_line_sync ("pactl get-sink-mute @DEFAULT_SINK@", &out, NULL, NULL, NULL) && out != NULL)
    {
      if (strstr (out, "yes") != NULL)
        vol_icon = "audio-volume-muted-symbolic";
      g_free (out);
      out = NULL;
    }
  if (g_strcmp0 (vol_icon, "audio-volume-muted-symbolic") != 0 &&
      g_spawn_command_line_sync ("pactl get-sink-volume @DEFAULT_SINK@", &out, NULL, NULL, NULL) && out != NULL)
    {
      gchar *pct_pos = strchr (out, '%');
      if (pct_pos != NULL)
        {
          gchar *p = pct_pos;
          while (p > out && g_ascii_isdigit (*(p - 1)))
            p--;
          gint vol = (gint) g_ascii_strtoll (p, NULL, 10);
          if (vol == 0)
            vol_icon = "audio-volume-muted-symbolic";
          else if (vol < 35)
            vol_icon = "audio-volume-low-symbolic";
          else if (vol < 70)
            vol_icon = "audio-volume-medium-symbolic";
        }
      g_free (out);
      out = NULL;
    }
  if (tb->qs_vol_img != NULL)
    gtk_image_set_from_icon_name (GTK_IMAGE (tb->qs_vol_img), vol_icon, GTK_ICON_SIZE_BUTTON);

  /* Battery state (real proportional fill, no text number) */
  gint bat_pct = -1;
  gboolean bat_charging = FALSE;
  if (read_real_battery (&bat_pct, &bat_charging) && tb->qs_bat_img != NULL)
    {
      GdkPixbuf *bpix = render_battery_pixbuf (bat_pct, bat_charging);
      if (bpix != NULL)
        {
          gtk_image_set_from_pixbuf (GTK_IMAGE (tb->qs_bat_img), bpix);
          g_object_unref (bpix);
        }
      gchar *tip = g_strdup_printf ("Battery: %d%%%s", bat_pct, bat_charging ? " (Charging)" : "");
      gtk_widget_set_tooltip_text (tb->qs_bat_img, tip);
      g_free (tip);
    }
  else if (tb->qs_bat_img != NULL)
    {
      gtk_image_set_from_icon_name (GTK_IMAGE (tb->qs_bat_img), "battery-missing-symbolic", GTK_ICON_SIZE_BUTTON);
      gtk_widget_set_tooltip_text (tb->qs_bat_img, "Battery unavailable");
    }

  return G_SOURCE_CONTINUE;
}

static void
on_show_desktop_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  if (tb->start_menu != NULL)
    gtk_widget_hide (tb->start_menu);
  if (tb->notif_win != NULL)
    gtk_widget_hide (tb->notif_win);
  if (tb->kbd_win != NULL)
    gtk_widget_hide (tb->kbd_win);
  if (tb->task_view_win != NULL)
    gtk_widget_hide (tb->task_view_win);

  gboolean showing = wnck_screen_get_showing_desktop (tb->screen);
  wnck_screen_toggle_showing_desktop (tb->screen, !showing);
}

static void
on_tv_window_clicked (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  WnckWindow *win = WNCK_WINDOW (user_data);
  if (tb != NULL && tb->task_view_win != NULL)
    gtk_widget_hide (tb->task_view_win);

  WnckWorkspace *ws = wnck_window_get_workspace (win);
  if (ws != NULL)
    wnck_workspace_activate (ws, gtk_get_current_event_time ());
  wnck_window_activate (win, gtk_get_current_event_time ());
}

static void
on_tv_close_clicked (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  WnckWindow *win = WNCK_WINDOW (user_data);
  wnck_window_close (win, gtk_get_current_event_time ());
  if (tb != NULL && tb->task_view_win != NULL)
    gtk_widget_hide (tb->task_view_win);
}

static void
on_tv_ws_clicked (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  WnckWorkspace *ws = WNCK_WORKSPACE (user_data);
  wnck_workspace_activate (ws, gtk_get_current_event_time ());
  if (tb != NULL && tb->task_view_win != NULL)
    gtk_widget_hide (tb->task_view_win);
}

static void
on_task_view_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;

  if (tb->start_menu != NULL)
    gtk_widget_hide (tb->start_menu);
  if (tb->notif_win != NULL)
    gtk_widget_hide (tb->notif_win);
  if (tb->kbd_win != NULL)
    gtk_widget_hide (tb->kbd_win);

  if (tb->task_view_win != NULL && gtk_widget_get_visible (tb->task_view_win))
    {
      gtk_widget_hide (tb->task_view_win);
      return;
    }

  if (tb->task_view_win == NULL)
    {
      tb->task_view_win = gtk_window_new (GTK_WINDOW_TOPLEVEL);
      gtk_style_context_add_class (gtk_widget_get_style_context (tb->task_view_win), "task-view-window");
      gtk_window_set_decorated (GTK_WINDOW (tb->task_view_win), FALSE);
      gtk_window_set_skip_taskbar_hint (GTK_WINDOW (tb->task_view_win), TRUE);
      gtk_window_set_skip_pager_hint (GTK_WINDOW (tb->task_view_win), TRUE);
      gtk_window_set_keep_above (GTK_WINDOW (tb->task_view_win), TRUE);
      gtk_window_set_type_hint (GTK_WINDOW (tb->task_view_win), GDK_WINDOW_TYPE_HINT_DIALOG);

      GdkScreen *gs = gtk_widget_get_screen (tb->task_view_win);
      GdkVisual *vis = gdk_screen_get_rgba_visual (gs);
      if (vis != NULL)
        gtk_widget_set_visual (tb->task_view_win, vis);
      gtk_widget_set_app_paintable (tb->task_view_win, TRUE);

      g_signal_connect (tb->task_view_win, "focus-out-event", G_CALLBACK (on_popup_focus_out), tb);
      g_signal_connect (tb->task_view_win, "key-press-event", G_CALLBACK (on_popup_key_press), tb);
    }

  GtkWidget *old_child = gtk_bin_get_child (GTK_BIN (tb->task_view_win));
  if (old_child != NULL)
    gtk_widget_destroy (old_child);

  GtkWidget *outer = gtk_box_new (GTK_ORIENTATION_VERTICAL, 12);
  gtk_style_context_add_class (gtk_widget_get_style_context (outer), "tv-outer");

  GtkWidget *hdr = gtk_label_new ("Task View");
  gtk_style_context_add_class (gtk_widget_get_style_context (hdr), "start-section-title");
  gtk_label_set_xalign (GTK_LABEL (hdr), 0.0);
  gtk_box_pack_start (GTK_BOX (outer), hdr, FALSE, FALSE, 0);

  GtkWidget *grid = gtk_grid_new ();
  gtk_grid_set_row_spacing (GTK_GRID (grid), 10);
  gtk_grid_set_column_spacing (GTK_GRID (grid), 10);

  wnck_screen_force_update (tb->screen);
  int col = 0, row = 0, count = 0;
  for (GList *l = wnck_screen_get_windows (tb->screen); l != NULL; l = l->next)
    {
      WnckWindow *win = WNCK_WINDOW (l->data);
      if (!should_show_window (win))
        continue;

      GtkWidget *card = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
      gtk_style_context_add_class (gtk_widget_get_style_context (card), "tv-card");

      GtkWidget *pick = gtk_button_new ();
      gtk_button_set_relief (GTK_BUTTON (pick), GTK_RELIEF_NONE);
      GtkWidget *phbox = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);

      GdkPixbuf *raw = wnck_window_get_icon (win);
      GtkWidget *img;
      if (raw != NULL)
        {
          GdkPixbuf *sc = gdk_pixbuf_scale_simple (raw, 28, 28, GDK_INTERP_BILINEAR);
          img = gtk_image_new_from_pixbuf (sc);
          g_object_unref (sc);
        }
      else
        {
          img = gtk_image_new_from_icon_name ("application-x-executable", GTK_ICON_SIZE_DND);
          gtk_image_set_pixel_size (GTK_IMAGE (img), 28);
        }

      GtkWidget *tbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
      const gchar *name = wnck_window_get_name (win);
      GtkWidget *tlbl = gtk_label_new (name ? name : "Window");
      gtk_style_context_add_class (gtk_widget_get_style_context (tlbl), "tv-card-title");
      gtk_label_set_xalign (GTK_LABEL (tlbl), 0.0);
      gtk_label_set_ellipsize (GTK_LABEL (tlbl), PANGO_ELLIPSIZE_END);
      gtk_label_set_max_width_chars (GTK_LABEL (tlbl), 22);

      WnckWorkspace *ws = wnck_window_get_workspace (win);
      gchar *ws_txt = ws ? g_strdup_printf ("Desktop %d", wnck_workspace_get_number (ws) + 1) : g_strdup ("All desktops");
      GtkWidget *slbl = gtk_label_new (ws_txt);
      gtk_style_context_add_class (gtk_widget_get_style_context (slbl), "tv-card-sub");
      gtk_label_set_xalign (GTK_LABEL (slbl), 0.0);
      g_free (ws_txt);

      gtk_box_pack_start (GTK_BOX (tbox), tlbl, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (tbox), slbl, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (phbox), img, FALSE, FALSE, 0);
      gtk_box_pack_start (GTK_BOX (phbox), tbox, TRUE, TRUE, 0);
      gtk_container_add (GTK_CONTAINER (pick), phbox);
      g_object_set_data (G_OBJECT (pick), "taskbar", tb);
      g_signal_connect (pick, "clicked", G_CALLBACK (on_tv_window_clicked), win);

      GtkWidget *close_btn = gtk_button_new_from_icon_name ("window-close-symbolic", GTK_ICON_SIZE_MENU);
      gtk_button_set_relief (GTK_BUTTON (close_btn), GTK_RELIEF_NONE);
      gtk_widget_set_valign (close_btn, GTK_ALIGN_CENTER);
      g_object_set_data (G_OBJECT (close_btn), "taskbar", tb);
      g_signal_connect (close_btn, "clicked", G_CALLBACK (on_tv_close_clicked), win);

      gtk_box_pack_start (GTK_BOX (card), pick, TRUE, TRUE, 0);
      gtk_box_pack_end (GTK_BOX (card), close_btn, FALSE, FALSE, 0);

      gtk_grid_attach (GTK_GRID (grid), card, col, row, 1, 1);
      count++;
      if (++col >= 3) { col = 0; row++; }
    }

  if (count == 0)
    {
      GtkWidget *empty = gtk_label_new ("No open windows");
      gtk_style_context_add_class (gtk_widget_get_style_context (empty), "notif-empty");
      gtk_grid_attach (GTK_GRID (grid), empty, 0, 0, 1, 1);
    }

  gtk_box_pack_start (GTK_BOX (outer), grid, TRUE, TRUE, 0);

  /* Workspaces strip */
  GtkWidget *ws_bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_style_context_add_class (gtk_widget_get_style_context (ws_bar), "tv-ws-bar");
  WnckWorkspace *active_ws = wnck_screen_get_active_workspace (tb->screen);
  for (GList *l = wnck_screen_get_workspaces (tb->screen); l != NULL; l = l->next)
    {
      WnckWorkspace *ws = WNCK_WORKSPACE (l->data);
      gchar *lbl = g_strdup_printf ("Desktop %d", wnck_workspace_get_number (ws) + 1);
      GtkWidget *wbtn = gtk_button_new_with_label (lbl);
      g_free (lbl);
      GtkStyleContext *wctx = gtk_widget_get_style_context (wbtn);
      gtk_style_context_add_class (wctx, "tv-ws-btn");
      if (ws == active_ws)
        gtk_style_context_add_class (wctx, "active");
      g_object_set_data (G_OBJECT (wbtn), "taskbar", tb);
      g_signal_connect (wbtn, "clicked", G_CALLBACK (on_tv_ws_clicked), ws);
      gtk_box_pack_start (GTK_BOX (ws_bar), wbtn, FALSE, FALSE, 0);
    }
  gtk_box_pack_end (GTK_BOX (outer), ws_bar, FALSE, FALSE, 0);

  gtk_container_add (GTK_CONTAINER (tb->task_view_win), outer);
  gtk_widget_show_all (tb->task_view_win);

  GtkRequisition req;
  gtk_widget_get_preferred_size (tb->task_view_win, NULL, &req);

  GdkDisplay *display = gdk_display_get_default ();
  GdkMonitor *monitor = gdk_display_get_primary_monitor (display);
  if (monitor == NULL)
    monitor = gdk_display_get_monitor (display, 0);
  GdkRectangle geom;
  gdk_monitor_get_geometry (monitor, &geom);

  gint tx = geom.x + (geom.width - req.width) / 2;
  gint ty = geom.y + geom.height - BAR_HEIGHT - BOTTOM_GAP - req.height - 12;
  gtk_window_move (GTK_WINDOW (tb->task_view_win), tx, ty);
  gtk_window_present (GTK_WINDOW (tb->task_view_win));
}

static gboolean
on_sigusr1_toggle_start (gpointer user_data)
{
  Taskbar *tb = user_data;
  if (tb != NULL && tb->start_btn != NULL)
    on_start_clicked (GTK_BUTTON (tb->start_btn), tb);
  return G_SOURCE_CONTINUE;
}

static void
load_css (void)
{
  GtkCssProvider *provider = gtk_css_provider_new ();
  gchar *path = g_build_filename (g_get_home_dir (), "projects/win11-taskbar/data/style.css", NULL);
  gtk_css_provider_load_from_path (provider, path, NULL);
  gtk_style_context_add_provider_for_screen (
      gdk_screen_get_default (),
      GTK_STYLE_PROVIDER (provider),
      GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_free (path);
  g_object_unref (provider);
}

static void
on_realize (GtkWidget *widget, gpointer user_data)
{
  (void) widget;
  position_taskbar ((Taskbar *) user_data);
}

int
main (int argc, char **argv)
{
  gtk_init (&argc, &argv);
  load_css ();

  Taskbar *tb = g_new0 (Taskbar, 1);
  tb->app_buttons = g_hash_table_new (g_direct_hash, g_direct_equal);
  tb->pinned_buttons = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  tb->pinned_ids = g_ptr_array_new_with_free_func (g_free);
  load_pinned_ids (tb);

  tb->window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->window), "taskbar-window");
  gtk_window_set_title (GTK_WINDOW (tb->window), "win11-taskbar");
  gtk_window_set_type_hint (GTK_WINDOW (tb->window), GDK_WINDOW_TYPE_HINT_DOCK);
  gtk_window_set_decorated (GTK_WINDOW (tb->window), FALSE);
  gtk_window_set_skip_taskbar_hint (GTK_WINDOW (tb->window), TRUE);
  gtk_window_set_skip_pager_hint (GTK_WINDOW (tb->window), TRUE);
  gtk_window_set_accept_focus (GTK_WINDOW (tb->window), TRUE);
  gtk_window_stick (GTK_WINDOW (tb->window));
  gtk_window_set_keep_above (GTK_WINDOW (tb->window), TRUE);

  GdkScreen *gs = gtk_widget_get_screen (tb->window);
  GdkVisual *vis = gdk_screen_get_rgba_visual (gs);
  if (vis != NULL)
    gtk_widget_set_visual (tb->window, vis);
  gtk_widget_set_app_paintable (tb->window, TRUE);

  tb->bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->bar), "taskbar-bar");
  gtk_container_add (GTK_CONTAINER (tb->window), tb->bar);
  gtk_drag_dest_set (tb->bar, GTK_DEST_DEFAULT_ALL, dnd_targets, 1, GDK_ACTION_MOVE);
  g_signal_connect (tb->bar, "drag-data-received", G_CALLBACK (on_apps_box_drag_data_received), tb);

  /* Center cluster: Start -> Search bar -> Pinned & Running apps */
  GtkWidget *center = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_halign (center, GTK_ALIGN_CENTER);
  gtk_box_set_center_widget (GTK_BOX (tb->bar), center);

  tb->start_btn = gtk_button_new ();
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->start_btn), "tb-btn");
  gtk_widget_set_tooltip_text (tb->start_btn, "Start");
  GtkWidget *start_img = gtk_image_new_from_icon_name ("view-app-grid-symbolic", GTK_ICON_SIZE_DND);
  gtk_image_set_pixel_size (GTK_IMAGE (start_img), 30);
  gtk_container_add (GTK_CONTAINER (tb->start_btn), start_img);
  g_signal_connect (tb->start_btn, "clicked", G_CALLBACK (on_start_clicked), tb);
  gtk_box_pack_start (GTK_BOX (center), tb->start_btn, FALSE, FALSE, 2);

  GtkWidget *tv_btn = gtk_button_new ();
  gtk_style_context_add_class (gtk_widget_get_style_context (tv_btn), "tb-btn");
  gtk_widget_set_tooltip_text (tv_btn, "Task View");
  GtkWidget *tv_img = gtk_image_new_from_icon_name ("view-paged-symbolic", GTK_ICON_SIZE_BUTTON);
  gtk_image_set_pixel_size (GTK_IMAGE (tv_img), 26);
  gtk_container_add (GTK_CONTAINER (tv_btn), tv_img);
  g_signal_connect (tv_btn, "clicked", G_CALLBACK (on_task_view_clicked), tb);
  gtk_box_pack_start (GTK_BOX (center), tv_btn, FALSE, FALSE, 2);

  tb->apps_box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
  gtk_drag_dest_set (tb->apps_box, GTK_DEST_DEFAULT_ALL, dnd_targets, 1, GDK_ACTION_MOVE);
  g_signal_connect (tb->apps_box, "drag-data-received", G_CALLBACK (on_apps_box_drag_data_received), tb);
  gtk_box_pack_start (GTK_BOX (center), tb->apps_box, FALSE, FALSE, 0);

  /* Right cluster: Keyboard layout -> Quick Settings -> Clock (Notifications + Calendar) */
  GtkWidget *right = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_box_pack_end (GTK_BOX (tb->bar), right, FALSE, FALSE, 0);

  gtk_box_pack_start (GTK_BOX (right), build_kbd_button (tb), FALSE, FALSE, 0);

  GtkWidget *qs_btn = gtk_button_new ();
  gtk_style_context_add_class (gtk_widget_get_style_context (qs_btn), "tb-btn");
  gtk_style_context_add_class (gtk_widget_get_style_context (qs_btn), "tb-qs-btn");
  gtk_widget_set_tooltip_text (qs_btn, "Quick Settings");
  GtkWidget *qs_box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  tb->qs_wifi_img = gtk_image_new_from_icon_name ("network-wireless-symbolic", GTK_ICON_SIZE_BUTTON);
  tb->qs_vol_img  = gtk_image_new_from_icon_name ("audio-volume-high-symbolic", GTK_ICON_SIZE_BUTTON);
  tb->qs_bat_img  = gtk_image_new_from_icon_name ("battery-good-symbolic", GTK_ICON_SIZE_BUTTON);
  gtk_image_set_pixel_size (GTK_IMAGE (tb->qs_wifi_img), 24);
  gtk_image_set_pixel_size (GTK_IMAGE (tb->qs_vol_img), 24);
  gtk_image_set_pixel_size (GTK_IMAGE (tb->qs_bat_img), 20);
  gtk_box_pack_start (GTK_BOX (qs_box), tb->qs_wifi_img, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (qs_box), tb->qs_vol_img,  FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (qs_box), tb->qs_bat_img,  FALSE, FALSE, 0);
  update_qs_icons (tb);
  g_timeout_add_seconds (5, update_qs_icons, tb);
  gtk_container_add (GTK_CONTAINER (qs_btn), qs_box);
  g_signal_connect (qs_btn, "clicked", G_CALLBACK (on_qs_clicked), tb);
  gtk_box_pack_start (GTK_BOX (right), qs_btn, FALSE, FALSE, 0);

  GtkWidget *clock_btn = gtk_button_new ();
  gtk_style_context_add_class (gtk_widget_get_style_context (clock_btn), "tb-btn");
  gtk_style_context_add_class (gtk_widget_get_style_context (clock_btn), "tb-clock-btn");
  gtk_widget_set_tooltip_text (clock_btn, "Notifications & Calendar");
  tb->clock_label = gtk_label_new ("");
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->clock_label), "tb-clock");
  gtk_label_set_justify (GTK_LABEL (tb->clock_label), GTK_JUSTIFY_RIGHT);
  gtk_container_add (GTK_CONTAINER (clock_btn), tb->clock_label);
  g_signal_connect (clock_btn, "clicked", G_CALLBACK (on_clock_clicked), tb);
  gtk_box_pack_start (GTK_BOX (right), clock_btn, FALSE, FALSE, 0);

  GtkWidget *sd_btn = gtk_button_new ();
  gtk_style_context_add_class (gtk_widget_get_style_context (sd_btn), "tb-show-desktop");
  gtk_widget_set_tooltip_text (sd_btn, "Show desktop");
  gtk_button_set_relief (GTK_BUTTON (sd_btn), GTK_RELIEF_NONE);
  g_signal_connect (sd_btn, "clicked", G_CALLBACK (on_show_desktop_clicked), tb);
  gtk_box_pack_end (GTK_BOX (right), sd_btn, FALSE, FALSE, 0);
  update_clock (tb);
  g_timeout_add_seconds (15, update_clock, tb);

  g_signal_connect (tb->window, "realize", G_CALLBACK (on_realize), tb);
  g_signal_connect (tb->window, "destroy", G_CALLBACK (gtk_main_quit), NULL);

  /* Load persisted pinned apps first */
  for (guint i = 0; i < tb->pinned_ids->len; i++)
    add_pinned_button (tb, g_ptr_array_index (tb->pinned_ids, i));

  tb->wnck_handle = wnck_handle_new (WNCK_CLIENT_TYPE_PAGER);
  tb->screen = wnck_handle_get_default_screen (tb->wnck_handle);
  wnck_screen_force_update (tb->screen);
  for (GList *l = wnck_screen_get_windows (tb->screen); l != NULL; l = l->next)
    on_window_opened (tb->screen, WNCK_WINDOW (l->data), tb);

  g_signal_connect (tb->screen, "window-opened", G_CALLBACK (on_window_opened), tb);
  g_signal_connect (tb->screen, "window-closed", G_CALLBACK (on_window_closed), tb);
  g_signal_connect (tb->screen, "active-window-changed", G_CALLBACK (on_active_window_changed), tb);

  gtk_widget_show_all (tb->window);
  g_unix_signal_add (SIGUSR1, on_sigusr1_toggle_start, tb);
  gtk_main ();
  return 0;
}
