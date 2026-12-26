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
#include <cairo/cairo-xlib.h>
#include <X11/extensions/Xcomposite.h>

#define THUMB_W         268
#define THUMB_H         156
#define HOVER_MAX_CARDS 5
#define TV_THUMB_W      320
#define TV_THUMB_H      196
#define TV_WS_W         216
#define TV_WS_H         122
#define TV_MAX_WS       8

#define BAR_HEIGHT     54
#define BOTTOM_GAP     0
#define SIDE_MARGIN    0
#define APP_ICON_SZ    36
#define MENU_WIDTH     580
#define MENU_HEIGHT    600
#define NOTIF_WIDTH    356
#define NOTIF_HEIGHT   610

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
  GtkWidget  *notif_outer;
  GtkWidget  *task_view_win;
  GtkWidget  *notif_list;
  GtkWidget  *notif_clear_btn;
  GtkWidget  *dnd_btn;
  gboolean    dnd_enabled;
  GtkWidget  *cal_time_lbl;
  GtkWidget  *cal_ampm_lbl;
  GtkWidget  *cal_date_lbl;
  GtkWidget  *cal_toggle_btn;
  GtkWidget  *cal_body_box;
  GtkWidget  *cal_month_lbl;
  GtkWidget  *cal_grid;
  gboolean    cal_collapsed;
  gint        cal_year;
  gint        cal_month;
  gint        cal_sel_year;
  gint        cal_sel_month;
  gint        cal_sel_day;
  guint       cal_tick_id;
  GtkWidget  *focus_minus_btn;
  GtkWidget  *focus_plus_btn;
  GtkWidget  *focus_dur_lbl;
  GtkWidget  *focus_start_btn;
  gint        focus_minutes;
  gint        focus_remaining_sec;
  gboolean    focus_running;
  gboolean    focus_prev_dnd;
  guint       focus_timer_id;
  WnckHandle *wnck_handle;
  WnckScreen *screen;
  GHashTable *app_groups;      /* group_key (char*) -> AppGroup* */
  GHashTable *win_to_group;    /* WnckWindow*       -> AppGroup* */
  GHashTable      *thumb_cache; /* WnckWindow* -> cairo_surface_t* */
  GtkWidget       *tv_windows_box;
  GtkWidget       *tv_ws_strip;
  cairo_surface_t *tv_wallpaper;
  gint        tv_selected_ws;
  guint       tv_refresh_id;
  GHashTable *pinned_buttons;  /* desktop_id        -> GtkWidget* */
  GPtrArray  *pinned_ids;      /* char* */
  GtkWidget  *hover_win;
  GtkWidget  *hover_box;
  gpointer    hover_group;     /* AppGroup* currently shown */
  guint       hover_show_id;
  guint       hover_hide_id;
  guint       hover_anim_id;
  gint64      hover_anim_start;
  gint        hover_start_x;
  gint        hover_start_y;
  gint        hover_target_x;
  gint        hover_target_y;
  gboolean    hover_anim_fade;
  gboolean    syncing_search;
} Taskbar;

typedef struct {
  Taskbar   *tb;
  gchar     *group_key;
  gchar     *desktop_id;
  GtkWidget *btn;
  GPtrArray *windows;          /* WnckWindow* */
} AppGroup;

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
static void hide_hover_preview (Taskbar *tb);
static void show_hover_preview (Taskbar *tb, AppGroup *grp);
static void app_group_free (gpointer data);
static void place_group_at_pinned_slot (Taskbar *tb, AppGroup *grp);
static void sync_pinned_visibility (Taskbar *tb);
static void rebuild_task_view (Taskbar *tb, gint select_ws);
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
  /* Pass 1a: exact StartupWMClass match against instance name (cls) first
   * so per-profile Chrome windows never get shadowed by google-chrome.desktop */
  if (cls != NULL)
    {
      for (GList *l = apps; l != NULL; l = l->next)
        {
          GAppInfo *info = G_APP_INFO (l->data);
          if (!G_IS_DESKTOP_APP_INFO (info))
            continue;
          const gchar *wm = g_desktop_app_info_get_startup_wm_class (G_DESKTOP_APP_INFO (info));
          if (wm != NULL && wm[0] != '\0' && g_ascii_strcasecmp (cls, wm) == 0)
            {
              matched = g_strdup (g_app_info_get_id (info));
              break;
            }
        }
    }

  /* Pass 1b: exact StartupWMClass match against class group name (grp) */
  if (matched == NULL && grp != NULL)
    {
      for (GList *l = apps; l != NULL; l = l->next)
        {
          GAppInfo *info = G_APP_INFO (l->data);
          if (!G_IS_DESKTOP_APP_INFO (info))
            continue;
          const gchar *wm = g_desktop_app_info_get_startup_wm_class (G_DESKTOP_APP_INFO (info));
          if (wm != NULL && wm[0] != '\0' && g_ascii_strcasecmp (grp, wm) == 0)
            {
              matched = g_strdup (g_app_info_get_id (info));
              break;
            }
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
on_ctx_close_group (GtkMenuItem *item, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (item), "taskbar");
  const gchar *key = user_data;
  if (tb == NULL || key == NULL)
    return;
  AppGroup *grp = g_hash_table_lookup (tb->app_groups, key);
  if (grp == NULL)
    return;
  guint32 ts = gtk_get_current_event_time ();
  GPtrArray *copy = g_ptr_array_new ();
  for (guint i = 0; i < grp->windows->len; i++)
    g_ptr_array_add (copy, g_ptr_array_index (grp->windows, i));
  for (guint i = 0; i < copy->len; i++)
    wnck_window_close (WNCK_WINDOW (g_ptr_array_index (copy, i)), ts);
  g_ptr_array_free (copy, TRUE);
}

static void
popup_taskbar_context_menu (Taskbar *tb, GtkWidget *btn, GdkEventButton *ev,
                            const gchar *desktop_id, AppGroup *grp)
{
  (void) btn;
  hide_hover_preview (tb);
  GtkWidget *menu = gtk_menu_new ();
  gboolean has_windows = (grp != NULL && grp->windows->len > 0);

  if (desktop_id != NULL)
    {
      GtkWidget *launch_item = gtk_menu_item_new_with_label (has_windows ? "New window" : "Open");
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

  if (has_windows)
    {
      if (desktop_id != NULL)
        gtk_menu_shell_append (GTK_MENU_SHELL (menu), gtk_separator_menu_item_new ());

      if (grp->windows->len == 1)
        {
          WnckWindow *win = WNCK_WINDOW (g_ptr_array_index (grp->windows, 0));
          GtkWidget *min_item = gtk_menu_item_new_with_label (
              wnck_window_is_minimized (win) ? "Restore" : "Minimize");
          g_signal_connect (min_item, "activate", G_CALLBACK (on_ctx_minimize_restore), win);
          gtk_menu_shell_append (GTK_MENU_SHELL (menu), min_item);

          GtkWidget *close_item = gtk_menu_item_new_with_label ("Close window");
          g_signal_connect (close_item, "activate", G_CALLBACK (on_ctx_close_win), win);
          gtk_menu_shell_append (GTK_MENU_SHELL (menu), close_item);
        }
      else
        {
          gchar *lbl = g_strdup_printf ("Close all windows (%u)", grp->windows->len);
          GtkWidget *close_all = gtk_menu_item_new_with_label (lbl);
          g_free (lbl);
          g_object_set_data (G_OBJECT (close_all), "taskbar", tb);
          g_signal_connect_data (close_all, "activate", G_CALLBACK (on_ctx_close_group),
                                 g_strdup (grp->group_key), free_str_notify, 0);
          gtk_menu_shell_append (GTK_MENU_SHELL (menu), close_all);
        }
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
  AppGroup *grp = g_object_get_data (G_OBJECT (btn), "app-group");
  popup_taskbar_context_menu (tb, btn, ev, desktop_id, grp);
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

  GHashTableIter giter;
  gpointer gkey, gval;
  g_hash_table_iter_init (&giter, tb->app_groups);
  while (g_hash_table_iter_next (&giter, &gkey, &gval))
    {
      AppGroup *grp = gval;
      if (grp->desktop_id != NULL && g_strcmp0 (grp->desktop_id, desktop_id) == 0)
        place_group_at_pinned_slot (tb, grp);
    }
  sync_pinned_visibility (tb);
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

/* ---------- Running Windows (Dynamic Chrome Badges + Grouping + Hover Close) ---------- */
static void
app_group_free (gpointer data)
{
  AppGroup *grp = data;
  if (grp == NULL)
    return;
  g_free (grp->group_key);
  g_free (grp->desktop_id);
  if (grp->windows != NULL)
    g_ptr_array_free (grp->windows, TRUE);
  g_free (grp);
}

/* Dynamically composite a Chrome profile photo or colored initial badge for any Chrome profile */
static GdkPixbuf *
build_chrome_profile_badge_pixbuf (WnckWindow *win)
{
  const gchar *cls = wnck_window_get_class_instance_name (win);
  const gchar *grp = wnck_window_get_class_group_name (win);
  gchar *profile_dir = NULL;
  gchar *profile_label = NULL;

  if (cls != NULL && g_ascii_strncasecmp (cls, "google-chrome", 13) == 0)
    {
      const gchar *lp = strchr (cls, '(');
      const gchar *rp = lp ? strrchr (lp, ')') : NULL;
      if (lp != NULL && rp != NULL && rp > lp + 1)
        {
          profile_dir = g_strndup (lp + 1, (gsize) (rp - lp - 1));
          gchar *base = g_path_get_basename (profile_dir);
          const gchar *clean = (base != NULL && base[0] == '_' && base[1] != '\0') ? base + 1 : base;
          if (clean != NULL && clean[0] != '\0')
            profile_label = g_strdup (clean);
          g_free (base);
        }
    }

  if (profile_label == NULL && grp != NULL && g_str_has_prefix (grp, "chrome-profile-"))
    {
      const gchar *suffix = grp + strlen ("chrome-profile-");
      if (suffix[0] != '\0')
        profile_label = g_strdup (suffix);
    }

  if (profile_dir == NULL && profile_label == NULL)
    return NULL;

  GdkPixbuf *base_pix = gtk_icon_theme_load_icon (gtk_icon_theme_get_default (),
                                                  "google-chrome",
                                                  APP_ICON_SZ,
                                                  GTK_ICON_LOOKUP_FORCE_SIZE,
                                                  NULL);
  if (base_pix == NULL)
    {
      GdkPixbuf *raw = wnck_window_get_icon (win);
      if (raw != NULL)
        base_pix = gdk_pixbuf_scale_simple (raw, APP_ICON_SZ, APP_ICON_SZ, GDK_INTERP_BILINEAR);
    }
  if (base_pix == NULL)
    {
      g_free (profile_dir);
      g_free (profile_label);
      return NULL;
    }

  GdkPixbuf *avatar_pix = NULL;
  if (profile_dir != NULL)
    {
      const gchar *candidates[] = {
        "Default/Google Profile Picture.png",
        "Profile 1/Google Profile Picture.png",
        "Google Profile Picture.png",
        NULL
      };
      for (int i = 0; candidates[i] != NULL; i++)
        {
          gchar *pic_path = g_build_filename (profile_dir, candidates[i], NULL);
          if (g_file_test (pic_path, G_FILE_TEST_IS_REGULAR))
            {
              avatar_pix = gdk_pixbuf_new_from_file_at_scale (pic_path, 16, 16, FALSE, NULL);
              g_free (pic_path);
              if (avatar_pix != NULL)
                break;
            }
          else
            g_free (pic_path);
        }
    }

  cairo_surface_t *surf = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, APP_ICON_SZ, APP_ICON_SZ);
  cairo_t *cr = cairo_create (surf);

  gdk_cairo_set_source_pixbuf (cr, base_pix, 0, 0);
  cairo_paint (cr);

  const double pi2 = 6.28318530717958647692;
  const double r = 8.0;
  const double cx = (double) APP_ICON_SZ - r - 1.0;
  const double cy = r + 1.0;

  cairo_arc (cr, cx, cy, r + 1.0, 0.0, pi2);
  cairo_set_source_rgba (cr, 0.08, 0.09, 0.12, 0.95);
  cairo_fill (cr);

  if (avatar_pix != NULL)
    {
      cairo_save (cr);
      cairo_arc (cr, cx, cy, r - 0.5, 0.0, pi2);
      cairo_clip (cr);
      gdk_cairo_set_source_pixbuf (cr, avatar_pix, cx - r, cy - r);
      cairo_paint (cr);
      cairo_restore (cr);
    }
  else
    {
      static const double palette[][3] = {
        { 0.20, 0.52, 0.96 },
        { 0.14, 0.72, 0.56 },
        { 0.92, 0.48, 0.18 },
        { 0.62, 0.42, 0.94 },
        { 0.88, 0.28, 0.46 },
        { 0.16, 0.66, 0.82 }
      };
      guint h = profile_label ? g_str_hash (profile_label) : 0;
      const double *c = palette[h % 6];

      cairo_arc (cr, cx, cy, r - 0.5, 0.0, pi2);
      cairo_set_source_rgb (cr, c[0], c[1], c[2]);
      cairo_fill (cr);

      if (profile_label != NULL && profile_label[0] != '\0')
        {
          char letter[2] = { g_ascii_toupper (profile_label[0]), '\0' };
          cairo_text_extents_t ext;
          cairo_select_font_face (cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
          cairo_set_font_size (cr, 10.5);
          cairo_text_extents (cr, letter, &ext);
          cairo_set_source_rgb (cr, 1.0, 1.0, 1.0);
          cairo_move_to (cr, cx - (ext.width / 2.0 + ext.x_bearing),
                             cy - (ext.height / 2.0 + ext.y_bearing));
          cairo_show_text (cr, letter);
        }
    }

  cairo_arc (cr, cx, cy, r, 0.0, pi2);
  cairo_set_source_rgba (cr, 1.0, 1.0, 1.0, 0.88);
  cairo_set_line_width (cr, 1.2);
  cairo_stroke (cr);

  GdkPixbuf *result = gdk_pixbuf_get_from_surface (surf, 0, 0, APP_ICON_SZ, APP_ICON_SZ);
  cairo_destroy (cr);
  cairo_surface_destroy (surf);
  g_object_unref (base_pix);
  if (avatar_pix != NULL)
    g_object_unref (avatar_pix);
  g_free (profile_dir);
  g_free (profile_label);
  return result;
}

/* Groups same-app windows together while keeping distinct Chrome profiles / WM_CLASS instances separate */
static gchar *
compute_window_group_key (WnckWindow *win, const gchar *desktop_id)
{
  const gchar *cls = wnck_window_get_class_instance_name (win);
  const gchar *grp = wnck_window_get_class_group_name (win);
  gchar *lcls = (cls != NULL && cls[0] != '\0') ? g_ascii_strdown (cls, -1) : NULL;
  gchar *lgrp = (grp != NULL && grp[0] != '\0') ? g_ascii_strdown (grp, -1) : NULL;
  gchar *key;

  if (desktop_id != NULL && lcls != NULL)
    key = g_strdup_printf ("app:%s|cls:%s", desktop_id, lcls);
  else if (desktop_id != NULL)
    key = g_strdup_printf ("app:%s", desktop_id);
  else if (lcls != NULL)
    key = g_strdup_printf ("cls:%s", lcls);
  else if (lgrp != NULL)
    key = g_strdup_printf ("grp:%s", lgrp);
  else
    key = g_strdup_printf ("win:%lu", wnck_window_get_xid (win));

  g_free (lcls);
  g_free (lgrp);
  return key;
}

static gboolean
any_other_flyout_visible (Taskbar *tb)
{
  if ((tb->start_menu != NULL && gtk_widget_get_visible (tb->start_menu)) ||
      (tb->task_view_win != NULL && gtk_widget_get_visible (tb->task_view_win)) ||
      (tb->notif_win != NULL && gtk_widget_get_visible (tb->notif_win)) ||
      (tb->kbd_win != NULL && gtk_widget_get_visible (tb->kbd_win)))
    return TRUE;

  if (tb->screen != NULL)
    {
      WnckWindow *active = wnck_screen_get_active_window (tb->screen);
      if (active != NULL && wnck_window_is_fullscreen (active))
        return TRUE;
    }
  return FALSE;
}

static gboolean
on_hover_anim_tick (gpointer user_data)
{
  Taskbar *tb = user_data;
  if (tb == NULL || tb->hover_win == NULL || !gtk_widget_get_visible (tb->hover_win))
    {
      if (tb != NULL)
        tb->hover_anim_id = 0;
      return G_SOURCE_REMOVE;
    }

  gdouble dur_us = tb->hover_anim_fade ? 150000.0 : 130000.0;
  gdouble elapsed = (gdouble) (g_get_monotonic_time () - tb->hover_anim_start);
  gdouble t = CLAMP (elapsed / dur_us, 0.0, 1.0);
  gdouble inv = 1.0 - t;
  gdouble ease = 1.0 - (inv * inv * inv);

  gdouble dx = (gdouble) (tb->hover_target_x - tb->hover_start_x) * ease;
  gdouble dy = (gdouble) (tb->hover_target_y - tb->hover_start_y) * ease;
  gint x = tb->hover_start_x + (gint) (dx >= 0.0 ? dx + 0.5 : dx - 0.5);
  gint y = tb->hover_start_y + (gint) (dy >= 0.0 ? dy + 0.5 : dy - 0.5);
  gtk_window_move (GTK_WINDOW (tb->hover_win), x, y);

  if (tb->hover_anim_fade)
    gtk_widget_set_opacity (tb->hover_win, ease);

  if (t >= 1.0)
    {
      gtk_window_move (GTK_WINDOW (tb->hover_win), tb->hover_target_x, tb->hover_target_y);
      gtk_widget_set_opacity (tb->hover_win, 1.0);
      tb->hover_anim_id = 0;
      return G_SOURCE_REMOVE;
    }
  return G_SOURCE_CONTINUE;
}

static void
hide_hover_preview (Taskbar *tb)
{
  if (tb == NULL)
    return;
  if (tb->hover_show_id != 0)
    {
      g_source_remove (tb->hover_show_id);
      tb->hover_show_id = 0;
    }
  if (tb->hover_hide_id != 0)
    {
      g_source_remove (tb->hover_hide_id);
      tb->hover_hide_id = 0;
    }
  if (tb->hover_anim_id != 0)
    {
      g_source_remove (tb->hover_anim_id);
      tb->hover_anim_id = 0;
    }
  tb->hover_group = NULL;
  if (tb->hover_win != NULL)
    {
      gtk_widget_hide (tb->hover_win);
      gtk_widget_set_opacity (tb->hover_win, 1.0);
    }
}

static gboolean
on_hover_poll_check (gpointer user_data)
{
  Taskbar *tb = user_data;
  AppGroup *grp = tb->hover_group;

  if (tb->hover_win == NULL || !gtk_widget_get_visible (tb->hover_win) ||
      grp == NULL || grp->btn == NULL || any_other_flyout_visible (tb))
    {
      tb->hover_hide_id = 0;
      hide_hover_preview (tb);
      return G_SOURCE_REMOVE;
    }

  if (tb->hover_anim_id != 0)
    return G_SOURCE_CONTINUE;

  GdkDisplay *display = gtk_widget_get_display (tb->window);
  GdkSeat *seat = display != NULL ? gdk_display_get_default_seat (display) : NULL;
  GdkDevice *pointer = seat != NULL ? gdk_seat_get_pointer (seat) : NULL;
  if (pointer == NULL)
    return G_SOURCE_CONTINUE;

  gint px = 0, py = 0;
  gdk_device_get_position (pointer, NULL, &px, &py);

  gint hx = 0, hy = 0, wx = 0, wy = 0, bx = 0, by = 0;
  GtkAllocation halloc, balloc, walloc;
  gtk_window_get_position (GTK_WINDOW (tb->hover_win), &hx, &hy);
  gtk_widget_get_allocation (tb->hover_win, &halloc);
  gtk_window_get_position (GTK_WINDOW (tb->window), &wx, &wy);
  gtk_widget_get_allocation (tb->window, &walloc);
  gtk_widget_get_allocation (grp->btn, &balloc);
  gtk_widget_translate_coordinates (grp->btn, tb->window, 0, 0, &bx, &by);

  gboolean in_card_or_bridge = (px >= hx - 6 && px <= hx + halloc.width + 6 &&
                                py >= hy - 6 && py <= wy + 2);
  gboolean in_btn = (px >= wx + bx - 2 && px <= wx + bx + balloc.width + 2 &&
                     py >= wy && py <= wy + walloc.height);

  if (in_card_or_bridge || in_btn)
    return G_SOURCE_CONTINUE;

  tb->hover_hide_id = 0;
  hide_hover_preview (tb);
  return G_SOURCE_REMOVE;
}

static void
destroy_child_widget (GtkWidget *widget, gpointer user_data)
{
  (void) user_data;
  gtk_widget_destroy (widget);
}

static void
cairo_rounded_rect (cairo_t *cr, double x, double y, double w, double h, double r)
{
  const double half_pi = 1.57079632679489661923;
  cairo_new_sub_path (cr);
  cairo_arc (cr, x + w - r, y + r,     r, -half_pi, 0.0);
  cairo_arc (cr, x + w - r, y + h - r, r, 0.0,      half_pi);
  cairo_arc (cr, x + r,     y + h - r, r, half_pi,  2.0 * half_pi);
  cairo_arc (cr, x + r,     y + r,     r, 2.0 * half_pi, 3.0 * half_pi);
  cairo_close_path (cr);
}

static void
destroy_cairo_surface (gpointer data)
{
  if (data != NULL)
    cairo_surface_destroy ((cairo_surface_t *) data);
}

static gint
get_taskbar_scale (Taskbar *tb)
{
  if (tb != NULL && tb->window != NULL)
    {
      gint sf = gtk_widget_get_scale_factor (tb->window);
      if (sf >= 1)
        return sf;
    }
  return 1;
}

/* Progressive 2x mipmap halving followed by CAIRO_FILTER_BEST (Lanczos) */
static cairo_surface_t *
scale_surface_crisp (cairo_surface_t *src, gint src_w, gint src_h, gint dst_w, gint dst_h)
{
  if (src == NULL || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0)
    return NULL;

  cairo_surface_t *cur = cairo_surface_reference (src);
  gint cw = src_w;
  gint ch = src_h;

  while (cw > dst_w * 2 && ch > dst_h * 2)
    {
      gint nw = MAX (dst_w, cw / 2);
      gint nh = MAX (dst_h, ch / 2);
      double csx = 1.0, csy = 1.0;
      cairo_surface_get_device_scale (cur, &csx, &csy);

      cairo_surface_t *next = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, nw, nh);
      cairo_t *cr = cairo_create (next);
      cairo_set_operator (cr, CAIRO_OPERATOR_SOURCE);
      cairo_scale (cr, ((double) nw * csx) / (double) cw, ((double) nh * csy) / (double) ch);
      cairo_set_source_surface (cr, cur, 0.0, 0.0);
      cairo_pattern_set_filter (cairo_get_source (cr), CAIRO_FILTER_BILINEAR);
      cairo_paint (cr);
      cairo_destroy (cr);

      cairo_surface_destroy (cur);
      cur = next;
      cw = nw;
      ch = nh;
    }

  double csx = 1.0, csy = 1.0;
  cairo_surface_get_device_scale (cur, &csx, &csy);

  cairo_surface_t *out = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, dst_w, dst_h);
  cairo_t *cr = cairo_create (out);
  cairo_set_operator (cr, CAIRO_OPERATOR_SOURCE);
  cairo_scale (cr, ((double) dst_w * csx) / (double) cw, ((double) dst_h * csy) / (double) ch);
  cairo_set_source_surface (cr, cur, 0.0, 0.0);
  cairo_pattern_set_filter (cairo_get_source (cr), CAIRO_FILTER_BEST);
  cairo_paint (cr);
  cairo_destroy (cr);

  cairo_surface_destroy (cur);
  return out;
}

/* Subtle 3x3 unsharp mask on opaque interior pixels to restore crispness to downscaled text */
static void
sharpen_opaque_surface (cairo_surface_t *surf, gint amount_pct)
{
  if (surf == NULL || amount_pct <= 0)
    return;

  cairo_surface_flush (surf);
  gint w = cairo_image_surface_get_width (surf);
  gint h = cairo_image_surface_get_height (surf);
  gint stride = cairo_image_surface_get_stride (surf);
  guchar *data = cairo_image_surface_get_data (surf);
  if (data == NULL || w < 3 || h < 3 || stride <= 0)
    return;

  gsize bytes = (gsize) h * (gsize) stride;
  guchar *orig = g_malloc (bytes);
  memcpy (orig, data, bytes);

  for (gint y = 1; y < h - 1; y++)
    {
      const guint32 *r0 = (const guint32 *) (orig + (gsize) (y - 1) * (gsize) stride);
      const guint32 *r1 = (const guint32 *) (orig + (gsize) y       * (gsize) stride);
      const guint32 *r2 = (const guint32 *) (orig + (gsize) (y + 1) * (gsize) stride);
      guint32       *dst = (guint32 *)      (data + (gsize) y       * (gsize) stride);

      for (gint x = 1; x < w - 1; x++)
        {
          guint32 c = r1[x];
          if ((c >> 24) != 0xff)
            continue;
          if (((r0[x - 1] & r0[x] & r0[x + 1] &
                r1[x - 1] &         r1[x + 1] &
                r2[x - 1] & r2[x] & r2[x + 1]) >> 24) != 0xff)
            continue;

          gint cr_c = (gint) ((c >> 16) & 0xff);
          gint cg_c = (gint) ((c >> 8)  & 0xff);
          gint cb_c = (gint) (c & 0xff);

          gint br = (4 * cr_c
                     + 2 * (gint) (((r1[x - 1] >> 16) & 0xff) + ((r1[x + 1] >> 16) & 0xff)
                                 + ((r0[x]     >> 16) & 0xff) + ((r2[x]     >> 16) & 0xff))
                     + (gint) (((r0[x - 1] >> 16) & 0xff) + ((r0[x + 1] >> 16) & 0xff)
                             + ((r2[x - 1] >> 16) & 0xff) + ((r2[x + 1] >> 16) & 0xff)) + 8) >> 4;
          gint bg = (4 * cg_c
                     + 2 * (gint) (((r1[x - 1] >> 8) & 0xff) + ((r1[x + 1] >> 8) & 0xff)
                                 + ((r0[x]     >> 8) & 0xff) + ((r2[x]     >> 8) & 0xff))
                     + (gint) (((r0[x - 1] >> 8) & 0xff) + ((r0[x + 1] >> 8) & 0xff)
                             + ((r2[x - 1] >> 8) & 0xff) + ((r2[x + 1] >> 8) & 0xff)) + 8) >> 4;
          gint bb = (4 * cb_c
                     + 2 * (gint) ((r1[x - 1] & 0xff) + (r1[x + 1] & 0xff)
                                 + (r0[x]     & 0xff) + (r2[x]     & 0xff))
                     + (gint) ((r0[x - 1] & 0xff) + (r0[x + 1] & 0xff)
                             + (r2[x - 1] & 0xff) + (r2[x + 1] & 0xff)) + 8) >> 4;

          gint nr = CLAMP (cr_c + ((cr_c - br) * amount_pct) / 100, 0, 255);
          gint ng = CLAMP (cg_c + ((cg_c - bg) * amount_pct) / 100, 0, 255);
          gint nb = CLAMP (cb_c + ((cb_c - bb) * amount_pct) / 100, 0, 255);

          dst[x] = 0xff000000u | ((guint32) nr << 16) | ((guint32) ng << 8) | (guint32) nb;
        }
    }

  g_free (orig);
  cairo_surface_mark_dirty (surf);
}

static cairo_surface_t *
capture_live_window_surface (Taskbar *tb, WnckWindow *win, gint out_w, gint out_h)
{
  if (tb == NULL || win == NULL || wnck_window_is_minimized (win))
    return NULL;

  GdkDisplay *gdk_dpy = gtk_widget_get_display (tb->window);
  if (gdk_dpy == NULL || !GDK_IS_X11_DISPLAY (gdk_dpy))
    return NULL;

  Display *dpy = GDK_DISPLAY_XDISPLAY (gdk_dpy);
  int ev_base = 0, err_base = 0;
  if (!XCompositeQueryExtension (dpy, &ev_base, &err_base))
    return NULL;

  Window client_xid = (Window) wnck_window_get_xid (win);
  if (client_xid == None)
    return NULL;

  cairo_surface_t *raw_surf = NULL;
  gint src_w = 0, src_h = 0;

  gdk_x11_display_error_trap_push (gdk_dpy);

  Window target = client_xid;
  for (int depth = 0; depth < 16; depth++)
    {
      Window root_ret = None, parent = None;
      Window *children = NULL;
      unsigned int nchildren = 0;
      if (!XQueryTree (dpy, target, &root_ret, &parent, &children, &nchildren))
        break;
      if (children != NULL)
        XFree (children);
      if (parent == None || parent == root_ret)
        break;
      target = parent;
    }

  XWindowAttributes attr;
  Pixmap pm = None;
  if (XGetWindowAttributes (dpy, target, &attr) &&
      attr.map_state == IsViewable && attr.width > 4 && attr.height > 4)
    {
      pm = XCompositeNameWindowPixmap (dpy, target);
      XSync (dpy, False);
    }

  if (gdk_x11_display_error_trap_pop (gdk_dpy) != 0)
    pm = None;

  if (pm != None)
    {
      gdk_x11_display_error_trap_push (gdk_dpy);
      cairo_surface_t *src_surf = cairo_xlib_surface_create (dpy, pm, attr.visual, attr.width, attr.height);
      if (src_surf != NULL && cairo_surface_status (src_surf) == CAIRO_STATUS_SUCCESS)
        {
          cairo_surface_t *tmp = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, attr.width, attr.height);
          cairo_t *rcr = cairo_create (tmp);
          cairo_set_operator (rcr, CAIRO_OPERATOR_SOURCE);
          cairo_set_source_surface (rcr, src_surf, 0.0, 0.0);
          cairo_paint (rcr);
          cairo_destroy (rcr);
          cairo_surface_flush (tmp);
          XSync (dpy, False);

          if (gdk_x11_display_error_trap_pop (gdk_dpy) == 0)
            {
              raw_surf = tmp;
              src_w = attr.width;
              src_h = attr.height;
            }
          else
            {
              cairo_surface_destroy (tmp);
            }
        }
      else
        {
          gdk_x11_display_error_trap_pop_ignored (gdk_dpy);
        }

      if (src_surf != NULL)
        cairo_surface_destroy (src_surf);

      gdk_x11_display_error_trap_push (gdk_dpy);
      XFreePixmap (dpy, pm);
      XSync (dpy, False);
      gdk_x11_display_error_trap_pop_ignored (gdk_dpy);
    }

  if (raw_surf == NULL)
    return NULL;

  gint sf = get_taskbar_scale (tb);
  gint pw = out_w * sf;
  gint ph = out_h * sf;
  double rad = 8.0 * (double) sf;

  double sx = (double) pw / (double) src_w;
  double sy = (double) ph / (double) src_h;
  double scale = MIN (sx, sy);
  gint draw_w = MAX (1, (gint) ((double) src_w * scale + 0.5));
  gint draw_h = MAX (1, (gint) ((double) src_h * scale + 0.5));
  gint ox = (pw - draw_w) / 2;
  gint oy = (ph - draw_h) / 2;

  cairo_surface_t *scaled = scale_surface_crisp (raw_surf, src_w, src_h, draw_w, draw_h);
  cairo_surface_destroy (raw_surf);
  if (scaled == NULL)
    return NULL;

  cairo_surface_t *dst_surf = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, pw, ph);
  cairo_t *cr = cairo_create (dst_surf);

  cairo_rounded_rect (cr, 0.0, 0.0, (double) pw, (double) ph, rad);
  cairo_clip (cr);

  cairo_set_source_rgba (cr, 0.04, 0.08, 0.16, 0.72);
  cairo_paint (cr);

  if (ox > 0 || oy > 0)
    {
      cairo_save (cr);
      cairo_rounded_rect (cr, (double) ox, (double) oy, (double) draw_w, (double) draw_h, 6.0 * (double) sf);
      cairo_clip (cr);
      cairo_set_source_surface (cr, scaled, (double) ox, (double) oy);
      cairo_paint (cr);
      cairo_restore (cr);
    }
  else
    {
      cairo_set_source_surface (cr, scaled, 0.0, 0.0);
      cairo_paint (cr);
    }
  cairo_surface_destroy (scaled);

  sharpen_opaque_surface (dst_surf, 36);

  cairo_rounded_rect (cr, 0.5 * sf, 0.5 * sf, (double) pw - (double) sf, (double) ph - (double) sf, rad);
  cairo_set_source_rgba (cr, 0.75, 0.87, 1.0, 0.18);
  cairo_set_line_width (cr, (double) sf);
  cairo_stroke (cr);
  cairo_destroy (cr);

  cairo_surface_set_device_scale (dst_surf, (double) sf, (double) sf);
  return dst_surf;
}

static cairo_surface_t *
build_fallback_surface (Taskbar *tb, WnckWindow *win, gint out_w, gint out_h)
{
  gint sf = get_taskbar_scale (tb);
  gint pw = out_w * sf;
  gint ph = out_h * sf;
  double rad = 7.0 * (double) sf;

  cairo_surface_t *dst_surf = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, pw, ph);
  cairo_t *cr = cairo_create (dst_surf);

  cairo_rounded_rect (cr, 0.0, 0.0, (double) pw, (double) ph, rad);
  cairo_clip (cr);

  cairo_set_source_rgba (cr, 0.13, 0.15, 0.20, 0.96);
  cairo_paint (cr);

  GdkPixbuf *icon = wnck_window_get_icon (win);
  if (icon != NULL)
    {
      gint isz = 56 * sf;
      GdkPixbuf *sc = gdk_pixbuf_scale_simple (icon, isz, isz, GDK_INTERP_HYPER);
      if (sc != NULL)
        {
          gdk_cairo_set_source_pixbuf (cr, sc, (pw - isz) / 2, (ph - isz) / 2);
          cairo_paint (cr);
          g_object_unref (sc);
        }
    }

  cairo_rounded_rect (cr, 0.5 * sf, 0.5 * sf, (double) pw - (double) sf, (double) ph - (double) sf, rad);
  cairo_set_source_rgba (cr, 1.0, 1.0, 1.0, 0.12);
  cairo_set_line_width (cr, (double) sf);
  cairo_stroke (cr);
  cairo_destroy (cr);

  cairo_surface_set_device_scale (dst_surf, (double) sf, (double) sf);
  return dst_surf;
}

static cairo_surface_t *
get_or_update_window_thumbnail (Taskbar *tb, WnckWindow *win, gint out_w, gint out_h)
{
  gint sf = get_taskbar_scale (tb);
  cairo_surface_t *live = capture_live_window_surface (tb, win, out_w, out_h);
  if (live != NULL)
    {
      cairo_surface_t *prev = g_hash_table_lookup (tb->thumb_cache, win);
      if (prev == NULL || out_w >= TV_THUMB_W ||
          cairo_image_surface_get_width (prev) <= out_w * sf)
        g_hash_table_replace (tb->thumb_cache, win, cairo_surface_reference (live));
      return live;
    }

  cairo_surface_t *cached = g_hash_table_lookup (tb->thumb_cache, win);
  if (cached != NULL)
    {
      gint cw = cairo_image_surface_get_width (cached);
      gint ch = cairo_image_surface_get_height (cached);
      gint pw = out_w * sf;
      gint ph = out_h * sf;
      if (cw == pw && ch == ph)
        return cairo_surface_reference (cached);

      cairo_surface_t *resized = scale_surface_crisp (cached, cw, ch, pw, ph);
      if (resized != NULL)
        {
          cairo_surface_set_device_scale (resized, (double) sf, (double) sf);
          return resized;
        }
    }

  return build_fallback_surface (tb, win, out_w, out_h);
}

static void
cache_window_thumbnail (Taskbar *tb, WnckWindow *win)
{
  if (tb == NULL || win == NULL || !g_hash_table_contains (tb->win_to_group, win))
    return;
  cairo_surface_t *live = capture_live_window_surface (tb, win, TV_THUMB_W, TV_THUMB_H);
  if (live != NULL)
    g_hash_table_replace (tb->thumb_cache, win, live);
}

static void
on_hover_row_activate (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  WnckWindow *win = WNCK_WINDOW (user_data);
  if (tb != NULL)
    {
      if (g_hash_table_contains (tb->win_to_group, win))
        wnck_window_activate (win, gtk_get_current_event_time ());
      hide_hover_preview (tb);
    }
}

static gboolean
on_hover_card_button_press (GtkWidget *widget, GdkEventButton *ev, gpointer user_data)
{
  if (ev->button != GDK_BUTTON_MIDDLE)
    return FALSE;
  Taskbar *tb = g_object_get_data (G_OBJECT (widget), "taskbar");
  WnckWindow *win = WNCK_WINDOW (user_data);
  if (tb != NULL && g_hash_table_contains (tb->win_to_group, win))
    wnck_window_close (win, ev->time);
  return TRUE;
}

static void
on_hover_row_close (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  WnckWindow *win = WNCK_WINDOW (user_data);
  if (tb != NULL && g_hash_table_contains (tb->win_to_group, win))
    wnck_window_close (win, gtk_get_current_event_time ());
}

static void
ensure_hover_window (Taskbar *tb)
{
  if (tb->hover_win != NULL)
    return;

  tb->hover_win = gtk_window_new (GTK_WINDOW_TOPLEVEL);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->hover_win), "hover-preview-window");
  gtk_window_set_decorated (GTK_WINDOW (tb->hover_win), FALSE);
  gtk_window_set_skip_taskbar_hint (GTK_WINDOW (tb->hover_win), TRUE);
  gtk_window_set_skip_pager_hint (GTK_WINDOW (tb->hover_win), TRUE);
  gtk_window_set_accept_focus (GTK_WINDOW (tb->hover_win), FALSE);
  gtk_window_set_keep_above (GTK_WINDOW (tb->hover_win), TRUE);
  gtk_window_set_type_hint (GTK_WINDOW (tb->hover_win), GDK_WINDOW_TYPE_HINT_UTILITY);

  GdkScreen *gs = gtk_widget_get_screen (tb->hover_win);
  GdkVisual *vis = gdk_screen_get_rgba_visual (gs);
  if (vis != NULL)
    gtk_widget_set_visual (tb->hover_win, vis);
  gtk_widget_set_app_paintable (tb->hover_win, TRUE);

  tb->hover_box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->hover_box), "hover-card-outer");
  gtk_container_add (GTK_CONTAINER (tb->hover_win), tb->hover_box);
}

static void
show_hover_preview (Taskbar *tb, AppGroup *grp)
{
  if (tb == NULL || grp == NULL || grp->windows->len == 0 || any_other_flyout_visible (tb))
    return;

  ensure_hover_window (tb);
  gboolean was_visible = gtk_widget_get_visible (tb->hover_win);
  gint prev_x = 0, prev_y = 0;
  if (was_visible)
    gtk_window_get_position (GTK_WINDOW (tb->hover_win), &prev_x, &prev_y);

  tb->hover_group = grp;

  gtk_container_foreach (GTK_CONTAINER (tb->hover_box), destroy_child_widget, NULL);

  gboolean use_cards = (grp->windows->len <= HOVER_MAX_CARDS);
  GtkStyleContext *octx = gtk_widget_get_style_context (tb->hover_box);
  if (use_cards)
    gtk_style_context_remove_class (octx, "list-mode");
  else
    gtk_style_context_add_class (octx, "list-mode");

  gtk_orientable_set_orientation (GTK_ORIENTABLE (tb->hover_box),
                                  use_cards ? GTK_ORIENTATION_HORIZONTAL : GTK_ORIENTATION_VERTICAL);
  gtk_box_set_spacing (GTK_BOX (tb->hover_box), use_cards ? 10 : 4);

  WnckWindow *active = wnck_screen_get_active_window (tb->screen);

  for (guint i = 0; i < grp->windows->len; i++)
    {
      WnckWindow *win = WNCK_WINDOW (g_ptr_array_index (grp->windows, i));
      const gchar *title = wnck_window_get_name (win);
      const gchar *safe_title = (title != NULL && title[0] != '\0') ? title : "Window";

      if (use_cards)
        {
          GtkWidget *card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
          GtkStyleContext *cctx = gtk_widget_get_style_context (card);
          gtk_style_context_add_class (cctx, "hover-thumb-card");
          if (win == active)
            gtk_style_context_add_class (cctx, "active");

          /* Top row: [icon + title]  [x] */
          GtkWidget *hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
          gtk_style_context_add_class (gtk_widget_get_style_context (hdr), "hover-thumb-hdr");

          GtkWidget *title_btn = gtk_button_new ();
          gtk_button_set_relief (GTK_BUTTON (title_btn), GTK_RELIEF_NONE);
          gtk_style_context_add_class (gtk_widget_get_style_context (title_btn), "hover-thumb-title-btn");
          gtk_widget_set_hexpand (title_btn, TRUE);

          GtkWidget *tbox = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
          GdkPixbuf *mini = wnck_window_get_mini_icon (win);
          if (mini != NULL)
            {
              GdkPixbuf *sc = gdk_pixbuf_scale_simple (mini, 16, 16, GDK_INTERP_HYPER);
              if (sc != NULL)
                {
                  gtk_box_pack_start (GTK_BOX (tbox), gtk_image_new_from_pixbuf (sc), FALSE, FALSE, 0);
                  g_object_unref (sc);
                }
            }

          GtkWidget *lbl = gtk_label_new (safe_title);
          gtk_style_context_add_class (gtk_widget_get_style_context (lbl), "hover-thumb-title");
          gtk_label_set_ellipsize (GTK_LABEL (lbl), PANGO_ELLIPSIZE_END);
          gtk_label_set_max_width_chars (GTK_LABEL (lbl), 24);
          gtk_label_set_xalign (GTK_LABEL (lbl), 0.0f);
          gtk_box_pack_start (GTK_BOX (tbox), lbl, TRUE, TRUE, 0);
          gtk_container_add (GTK_CONTAINER (title_btn), tbox);

          g_object_set_data (G_OBJECT (title_btn), "taskbar", tb);
          g_signal_connect (title_btn, "clicked", G_CALLBACK (on_hover_row_activate), win);
          g_signal_connect (title_btn, "button-press-event", G_CALLBACK (on_hover_card_button_press), win);

          GtkWidget *close_btn = gtk_button_new_with_label ("×");
          gtk_button_set_relief (GTK_BUTTON (close_btn), GTK_RELIEF_NONE);
          gtk_style_context_add_class (gtk_widget_get_style_context (close_btn), "hover-win-close");
          g_object_set_data (G_OBJECT (close_btn), "taskbar", tb);
          g_signal_connect (close_btn, "clicked", G_CALLBACK (on_hover_row_close), win);

          gtk_box_pack_start (GTK_BOX (hdr), title_btn, TRUE, TRUE, 0);
          gtk_box_pack_end (GTK_BOX (hdr), close_btn, FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (card), hdr, FALSE, FALSE, 0);

          /* Live thumbnail preview body */
          GtkWidget *thumb_btn = gtk_button_new ();
          gtk_button_set_relief (GTK_BUTTON (thumb_btn), GTK_RELIEF_NONE);
          gtk_style_context_add_class (gtk_widget_get_style_context (thumb_btn), "hover-thumb-btn");

          cairo_surface_t *thumb = get_or_update_window_thumbnail (tb, win, THUMB_W, THUMB_H);
          if (thumb != NULL)
            {
              gtk_container_add (GTK_CONTAINER (thumb_btn), gtk_image_new_from_surface (thumb));
              cairo_surface_destroy (thumb);
            }

          g_object_set_data (G_OBJECT (thumb_btn), "taskbar", tb);
          g_signal_connect (thumb_btn, "clicked", G_CALLBACK (on_hover_row_activate), win);
          g_signal_connect (thumb_btn, "button-press-event", G_CALLBACK (on_hover_card_button_press), win);

          gtk_box_pack_start (GTK_BOX (card), thumb_btn, FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (tb->hover_box), card, FALSE, FALSE, 0);
        }
      else
        {
          /* Overflow (>6 windows): compact Windows 11 vertical list */
          GtkWidget *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
          GtkStyleContext *rctx = gtk_widget_get_style_context (row);
          gtk_style_context_add_class (rctx, "hover-win-row");
          if (win == active)
            gtk_style_context_add_class (rctx, "active");

          GtkWidget *main_btn = gtk_button_new ();
          gtk_button_set_relief (GTK_BUTTON (main_btn), GTK_RELIEF_NONE);
          gtk_style_context_add_class (gtk_widget_get_style_context (main_btn), "hover-win-main");
          gtk_widget_set_hexpand (main_btn, TRUE);

          GtkWidget *inner = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
          GdkPixbuf *mini = wnck_window_get_mini_icon (win);
          if (mini != NULL)
            {
              GdkPixbuf *sc = gdk_pixbuf_scale_simple (mini, 16, 16, GDK_INTERP_BILINEAR);
              if (sc != NULL)
                {
                  gtk_box_pack_start (GTK_BOX (inner), gtk_image_new_from_pixbuf (sc), FALSE, FALSE, 0);
                  g_object_unref (sc);
                }
            }

          GtkWidget *lbl = gtk_label_new (safe_title);
          gtk_style_context_add_class (gtk_widget_get_style_context (lbl), "hover-win-title");
          gtk_label_set_ellipsize (GTK_LABEL (lbl), PANGO_ELLIPSIZE_END);
          gtk_label_set_max_width_chars (GTK_LABEL (lbl), 30);
          gtk_label_set_xalign (GTK_LABEL (lbl), 0.0f);
          gtk_box_pack_start (GTK_BOX (inner), lbl, TRUE, TRUE, 0);
          gtk_container_add (GTK_CONTAINER (main_btn), inner);

          g_object_set_data (G_OBJECT (main_btn), "taskbar", tb);
          g_signal_connect (main_btn, "clicked", G_CALLBACK (on_hover_row_activate), win);
          g_signal_connect (main_btn, "button-press-event", G_CALLBACK (on_hover_card_button_press), win);

          GtkWidget *close_btn = gtk_button_new_with_label ("×");
          gtk_button_set_relief (GTK_BUTTON (close_btn), GTK_RELIEF_NONE);
          gtk_style_context_add_class (gtk_widget_get_style_context (close_btn), "hover-win-close");
          g_object_set_data (G_OBJECT (close_btn), "taskbar", tb);
          g_signal_connect (close_btn, "clicked", G_CALLBACK (on_hover_row_close), win);

          gtk_box_pack_start (GTK_BOX (row), main_btn, TRUE, TRUE, 0);
          gtk_box_pack_end (GTK_BOX (row), close_btn, FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (tb->hover_box), row, FALSE, FALSE, 0);
        }
    }

  gtk_widget_show_all (tb->hover_box);

  GtkRequisition nat;
  gtk_widget_get_preferred_size (tb->hover_box, NULL, &nat);
  gint pop_w = use_cards ? MAX (nat.width, THUMB_W + 52) : MAX (nat.width, 284);
  gint pop_h = nat.height;
  gtk_window_resize (GTK_WINDOW (tb->hover_win), pop_w, pop_h);

  gint wx = 0, wy = 0, bx = 0, by = 0;
  GtkAllocation balloc;
  gtk_window_get_position (GTK_WINDOW (tb->window), &wx, &wy);
  gtk_widget_get_allocation (grp->btn, &balloc);
  gtk_widget_translate_coordinates (grp->btn, tb->window, 0, 0, &bx, &by);

  GdkDisplay *display = gtk_widget_get_display (tb->window);
  GdkWindow *gwin = gtk_widget_get_window (tb->window);
  GdkRectangle mgeom = { 0, 0, 1920, 1080 };
  if (display != NULL && gwin != NULL)
    {
      GdkMonitor *mon = gdk_display_get_monitor_at_window (display, gwin);
      if (mon != NULL)
        gdk_monitor_get_geometry (mon, &mgeom);
    }

  /* Account for transparent 16px L/R and 18px bottom drop-shadow padding */
  gint pop_x = wx + bx + (balloc.width / 2) - (pop_w / 2);
  if (pop_x < mgeom.x - 8)
    pop_x = mgeom.x - 8;
  if (pop_x + pop_w > mgeom.x + mgeom.width + 8)
    pop_x = mgeom.x + mgeom.width - pop_w + 8;

  gint pop_y = wy - pop_h + 10;
  if (pop_y < mgeom.y - 4)
    pop_y = mgeom.y - 4;

  if (tb->hover_anim_id != 0)
    {
      g_source_remove (tb->hover_anim_id);
      tb->hover_anim_id = 0;
    }

  tb->hover_target_x = pop_x;
  tb->hover_target_y = pop_y;
  tb->hover_anim_start = g_get_monotonic_time ();

  if (!was_visible)
    {
      tb->hover_start_x = pop_x;
      tb->hover_start_y = pop_y + 10;
      tb->hover_anim_fade = TRUE;
      gtk_widget_set_opacity (tb->hover_win, 0.0);
      gtk_window_move (GTK_WINDOW (tb->hover_win), tb->hover_start_x, tb->hover_start_y);
      gtk_widget_show (tb->hover_win);
      tb->hover_anim_id = g_timeout_add (16, on_hover_anim_tick, tb);
    }
  else if (prev_x != pop_x || prev_y != pop_y)
    {
      tb->hover_start_x = prev_x;
      tb->hover_start_y = prev_y;
      tb->hover_anim_fade = FALSE;
      gtk_widget_set_opacity (tb->hover_win, 1.0);
      gtk_window_move (GTK_WINDOW (tb->hover_win), prev_x, prev_y);
      gtk_widget_show (tb->hover_win);
      tb->hover_anim_id = g_timeout_add (16, on_hover_anim_tick, tb);
    }
  else
    {
      gtk_widget_set_opacity (tb->hover_win, 1.0);
      gtk_window_move (GTK_WINDOW (tb->hover_win), pop_x, pop_y);
      gtk_widget_show (tb->hover_win);
    }

  if (tb->hover_hide_id == 0)
    tb->hover_hide_id = g_timeout_add (200, on_hover_poll_check, tb);
}

typedef struct {
  Taskbar *tb;
  gchar   *group_key;
} HoverDelayData;

static gboolean
on_hover_show_timeout (gpointer user_data)
{
  HoverDelayData *d = user_data;
  Taskbar *tb = d->tb;
  tb->hover_show_id = 0;
  AppGroup *grp = g_hash_table_lookup (tb->app_groups, d->group_key);
  if (grp != NULL)
    show_hover_preview (tb, grp);
  return G_SOURCE_REMOVE;
}

static void
hover_delay_free (gpointer data)
{
  HoverDelayData *d = data;
  g_free (d->group_key);
  g_free (d);
}

static gboolean
on_group_enter (GtkWidget *btn, GdkEventCrossing *ev, gpointer user_data)
{
  (void) btn;
  if (ev->detail == GDK_NOTIFY_INFERIOR)
    return FALSE;
  AppGroup *grp = user_data;
  Taskbar *tb = grp->tb;

  if (tb->hover_show_id != 0)
    {
      g_source_remove (tb->hover_show_id);
      tb->hover_show_id = 0;
    }

  if (any_other_flyout_visible (tb))
    return FALSE;

  if (tb->hover_win != NULL && gtk_widget_get_visible (tb->hover_win))
    {
      if (tb->hover_group != grp)
        show_hover_preview (tb, grp);
      return FALSE;
    }

  HoverDelayData *d = g_new0 (HoverDelayData, 1);
  d->tb = tb;
  d->group_key = g_strdup (grp->group_key);
  tb->hover_show_id = g_timeout_add_full (G_PRIORITY_DEFAULT, 170,
                                          on_hover_show_timeout, d, hover_delay_free);
  return FALSE;
}

static gboolean
on_group_leave (GtkWidget *btn, GdkEventCrossing *ev, gpointer user_data)
{
  (void) btn;
  if (ev->detail == GDK_NOTIFY_INFERIOR)
    return FALSE;
  AppGroup *grp = user_data;
  Taskbar *tb = grp->tb;
  if (tb->hover_show_id != 0)
    {
      g_source_remove (tb->hover_show_id);
      tb->hover_show_id = 0;
    }
  return FALSE;
}

static void
on_group_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  AppGroup *grp = user_data;
  if (grp == NULL || grp->windows->len == 0)
    return;

  Taskbar *tb = grp->tb;
  guint32 ts = gtk_get_current_event_time ();

  if (grp->windows->len == 1)
    {
      WnckWindow *win = WNCK_WINDOW (g_ptr_array_index (grp->windows, 0));
      hide_hover_preview (tb);
      if (wnck_window_is_active (win) && !wnck_window_is_minimized (win))
        wnck_window_minimize (win);
      else
        wnck_window_activate (win, ts);
      return;
    }

  /* Multi-window group: cycle to next window and keep the hover list visible */
  WnckWindow *active = wnck_screen_get_active_window (tb->screen);
  gint active_idx = -1;
  for (guint i = 0; i < grp->windows->len; i++)
    {
      if (g_ptr_array_index (grp->windows, i) == active)
        {
          active_idx = (gint) i;
          break;
        }
    }
  guint next_idx = (active_idx >= 0) ? ((guint) (active_idx + 1) % grp->windows->len) : 0;
  WnckWindow *target = WNCK_WINDOW (g_ptr_array_index (grp->windows, next_idx));
  wnck_window_activate (target, ts);
  show_hover_preview (tb, grp);
}

static void
update_group_visual (AppGroup *grp)
{
  if (grp == NULL || grp->btn == NULL)
    return;
  GtkStyleContext *ctx = gtk_widget_get_style_context (grp->btn);
  if (grp->windows->len > 1)
    gtk_style_context_add_class (ctx, "multi");
  else
    gtk_style_context_remove_class (ctx, "multi");
}

static void
update_active_highlight (Taskbar *tb)
{
  WnckWindow *active = wnck_screen_get_active_window (tb->screen);
  GHashTableIter iter;
  gpointer key, val;

  g_hash_table_iter_init (&iter, tb->app_groups);
  while (g_hash_table_iter_next (&iter, &key, &val))
    {
      AppGroup *grp = val;
      gboolean is_active = FALSE;
      for (guint i = 0; i < grp->windows->len; i++)
        {
          if (g_ptr_array_index (grp->windows, i) == active)
            {
              is_active = TRUE;
              break;
            }
        }
      GtkStyleContext *ctx = gtk_widget_get_style_context (grp->btn);
      if (is_active)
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
place_group_at_pinned_slot (Taskbar *tb, AppGroup *grp)
{
  if (tb == NULL || grp == NULL || grp->btn == NULL || grp->desktop_id == NULL)
    return;
  GtkWidget *pbtn = g_hash_table_lookup (tb->pinned_buttons, grp->desktop_id);
  if (pbtn == NULL)
    return;

  gint ppos = -1, gpos = -1;
  gtk_container_child_get (GTK_CONTAINER (tb->apps_box), pbtn, "position", &ppos, NULL);
  gtk_container_child_get (GTK_CONTAINER (tb->apps_box), grp->btn, "position", &gpos, NULL);
  if (ppos >= 0 && gpos != ppos - 1)
    {
      gint target = (gpos >= 0 && gpos < ppos) ? (ppos - 1) : ppos;
      gtk_box_reorder_child (GTK_BOX (tb->apps_box), grp->btn, target);
    }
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

      GHashTableIter giter;
      gpointer gkey, gval;
      g_hash_table_iter_init (&giter, tb->app_groups);
      while (g_hash_table_iter_next (&giter, &gkey, &gval))
        {
          AppGroup *grp = gval;
          if (grp->desktop_id != NULL && g_strcmp0 (grp->desktop_id, pid) == 0)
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
  if (!should_show_window (win) || g_hash_table_contains (tb->win_to_group, win))
    return;

  gchar *desktop_id = guess_desktop_id_for_window (win);
  gchar *group_key = compute_window_group_key (win, desktop_id);

  AppGroup *existing = g_hash_table_lookup (tb->app_groups, group_key);
  if (existing != NULL)
    {
      g_ptr_array_add (existing->windows, win);
      g_hash_table_insert (tb->win_to_group, win, existing);
      update_group_visual (existing);
      update_active_highlight (tb);
      if (tb->hover_group == existing && tb->hover_win != NULL && gtk_widget_get_visible (tb->hover_win))
        show_hover_preview (tb, existing);
      g_free (group_key);
      g_free (desktop_id);
      return;
    }

  AppGroup *grp = g_new0 (AppGroup, 1);
  grp->tb = tb;
  grp->group_key = group_key;
  grp->desktop_id = desktop_id;
  grp->windows = g_ptr_array_new ();
  g_ptr_array_add (grp->windows, win);

  GtkWidget *btn = gtk_button_new ();
  GtkStyleContext *ctx = gtk_widget_get_style_context (btn);
  gtk_style_context_add_class (ctx, "tb-btn");
  gtk_style_context_add_class (ctx, "running");
  gtk_button_set_relief (GTK_BUTTON (btn), GTK_RELIEF_NONE);
  gtk_widget_set_has_tooltip (btn, FALSE);
  gtk_widget_add_events (btn, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);

  GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_halign (vbox, GTK_ALIGN_CENTER);
  gtk_widget_set_valign (vbox, GTK_ALIGN_CENTER);

  GdkPixbuf *scaled = NULL;
  GtkWidget *img = NULL;

  /* 1. Use explicit custom PNG from .desktop if present (e.g. ebisa.png, noni.png) */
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
          g_object_unref (info);
        }
    }

  /* 2. Dynamically badge any Chrome profile without a custom PNG (kai, rice, future profiles) */
  if (img == NULL)
    {
      scaled = build_chrome_profile_badge_pixbuf (win);
      if (scaled != NULL)
        img = gtk_image_new_from_pixbuf (scaled);
    }

  /* 3. Standard themed icon from .desktop */
  if (img == NULL && desktop_id != NULL)
    {
      GAppInfo *info = find_app_info_by_id (desktop_id);
      if (info != NULL)
        {
          GIcon *gicon = g_app_info_get_icon (info);
          if (gicon != NULL)
            {
              img = gtk_image_new_from_gicon (gicon, GTK_ICON_SIZE_DND);
              gtk_image_set_pixel_size (GTK_IMAGE (img), APP_ICON_SZ);
            }
          g_object_unref (info);
        }
    }

  /* 4. Fallback to raw window icon */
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
  grp->btn = btn;
  g_object_set_data (G_OBJECT (btn), "app-group", grp);
  if (desktop_id != NULL)
    g_object_set_data_full (G_OBJECT (btn), "desktop-id", g_strdup (desktop_id), g_free);

  g_signal_connect (btn, "clicked", G_CALLBACK (on_group_clicked), grp);
  g_signal_connect (btn, "button-press-event", G_CALLBACK (on_taskbar_btn_press), tb);
  g_signal_connect (btn, "enter-notify-event", G_CALLBACK (on_group_enter), grp);
  g_signal_connect (btn, "leave-notify-event", G_CALLBACK (on_group_leave), grp);

  attach_dnd (btn, tb, scaled);
  if (scaled != NULL)
    g_object_unref (scaled);

  gtk_box_pack_start (GTK_BOX (tb->apps_box), btn, FALSE, FALSE, 2);
  gtk_widget_show_all (btn);
  g_hash_table_insert (tb->app_groups, g_strdup (grp->group_key), grp);
  g_hash_table_insert (tb->win_to_group, win, grp);
  place_group_at_pinned_slot (tb, grp);
  update_group_visual (grp);
  sync_pinned_visibility (tb);
  update_active_highlight (tb);
}

static void
on_window_closed (WnckScreen *screen, WnckWindow *win, gpointer user_data)
{
  (void) screen;
  Taskbar *tb = user_data;
  AppGroup *grp = g_hash_table_lookup (tb->win_to_group, win);
  if (grp == NULL)
    return;

  g_hash_table_remove (tb->win_to_group, win);
  g_hash_table_remove (tb->thumb_cache, win);
  g_ptr_array_remove (grp->windows, win);

  if (grp->windows->len == 0)
    {
      if (tb->hover_group == grp)
        hide_hover_preview (tb);
      gtk_widget_destroy (grp->btn);
      g_hash_table_remove (tb->app_groups, grp->group_key);
      sync_pinned_visibility (tb);
    }
  else
    {
      update_group_visual (grp);
      update_active_highlight (tb);
      if (tb->hover_group == grp && tb->hover_win != NULL && gtk_widget_get_visible (tb->hover_win))
        show_hover_preview (tb, grp);
    }
}

static void
on_active_window_changed (WnckScreen *screen, WnckWindow *prev, gpointer user_data)
{
  (void) screen;
  Taskbar *tb = user_data;
  if (prev != NULL && !wnck_window_is_minimized (prev))
    cache_window_thumbnail (tb, prev);
  update_active_highlight (tb);
  if (any_other_flyout_visible (tb))
    hide_hover_preview (tb);
}

static void
hide_stale_tooltips (Taskbar *tb)
{
  (void) tb;
  GList *toplevels = gtk_window_list_toplevels ();
  for (GList *l = toplevels; l != NULL; l = l->next)
    {
      GtkWidget *w = GTK_WIDGET (l->data);
      if (!GTK_IS_WINDOW (w) || !gtk_widget_get_visible (w))
        continue;
      if (gtk_window_get_window_type (GTK_WINDOW (w)) != GTK_WINDOW_POPUP)
        continue;
      if (gtk_window_get_type_hint (GTK_WINDOW (w)) == GDK_WINDOW_TYPE_HINT_TOOLTIP ||
          gtk_style_context_has_class (gtk_widget_get_style_context (w), "tooltip") ||
          g_strcmp0 (gtk_widget_get_name (w), "gtk-tooltip") == 0)
        {
          gtk_widget_hide (w);
        }
    }
  g_list_free (toplevels);
}

static gboolean
on_bar_dismiss_tooltips (GtkWidget *widget, GdkEvent *event, gpointer user_data)
{
  (void) widget;
  (void) event;
  hide_stale_tooltips ((Taskbar *) user_data);
  return FALSE;
}

static void
on_active_window_dismiss_tooltips (WnckScreen *screen, WnckWindow *prev, gpointer user_data)
{
  (void) screen;
  (void) prev;
  hide_stale_tooltips ((Taskbar *) user_data);
}

static gboolean
on_tooltip_guard (GtkWidget  *widget,
                  gint        x,
                  gint        y,
                  gboolean    keyboard,
                  GtkTooltip *tooltip,
                  gpointer    user_data)
{
  (void) x;
  (void) y;
  (void) keyboard;
  (void) tooltip;
  Taskbar *tb = user_data;

  if (tb == NULL || tb->window == NULL || !gtk_widget_get_visible (tb->window))
    {
      g_signal_stop_emission_by_name (widget, "query-tooltip");
      return FALSE;
    }

  if ((tb->start_menu != NULL && gtk_widget_get_visible (tb->start_menu)) ||
      (tb->task_view_win != NULL && gtk_widget_get_visible (tb->task_view_win)) ||
      (tb->notif_win != NULL && gtk_widget_get_visible (tb->notif_win)) ||
      (tb->kbd_win != NULL && gtk_widget_get_visible (tb->kbd_win)) ||
      (tb->hover_win != NULL && gtk_widget_get_visible (tb->hover_win)))
    {
      g_signal_stop_emission_by_name (widget, "query-tooltip");
      return FALSE;
    }

  if (tb->screen != NULL)
    {
      WnckWindow *active = wnck_screen_get_active_window (tb->screen);
      if (active != NULL && wnck_window_is_fullscreen (active))
        {
          g_signal_stop_emission_by_name (widget, "query-tooltip");
          return FALSE;
        }
    }

  GdkDisplay *display = gtk_widget_get_display (tb->window);
  GdkSeat *seat = display != NULL ? gdk_display_get_default_seat (display) : NULL;
  GdkDevice *pointer = seat != NULL ? gdk_seat_get_pointer (seat) : NULL;
  if (pointer != NULL)
    {
      gint px = 0, py = 0, wx = 0, wy = 0;
      GtkAllocation alloc;
      gdk_device_get_position (pointer, NULL, &px, &py);
      gtk_window_get_position (GTK_WINDOW (tb->window), &wx, &wy);
      gtk_widget_get_allocation (tb->window, &alloc);
      if (px < wx || px >= wx + alloc.width || py < wy || py >= wy + alloc.height)
        {
          g_signal_stop_emission_by_name (widget, "query-tooltip");
          return FALSE;
        }
    }

  return FALSE;
}

static void
attach_tooltip_guard_recursive (GtkWidget *widget, gpointer user_data)
{
  if (widget == NULL)
    return;
  if (!GPOINTER_TO_INT (g_object_get_data (G_OBJECT (widget), "qs-tt-guard")))
    {
      g_object_set_data (G_OBJECT (widget), "qs-tt-guard", GINT_TO_POINTER (1));
      g_signal_connect (widget, "query-tooltip", G_CALLBACK (on_tooltip_guard), user_data);
      if (GTK_IS_BUTTON (widget))
        g_signal_connect (widget, "button-press-event", G_CALLBACK (on_bar_dismiss_tooltips), user_data);
    }
  if (GTK_IS_CONTAINER (widget))
    gtk_container_foreach (GTK_CONTAINER (widget), attach_tooltip_guard_recursive, user_data);
}

static void
on_apps_box_child_added (GtkContainer *container, GtkWidget *widget, gpointer user_data)
{
  (void) container;
  attach_tooltip_guard_recursive (widget, user_data);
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

/* ---------- Notification + Calendar Flyout (Windows 11 Two-Card Style) ---------- */
static void
clear_container (GtkWidget *container)
{
  GList *children = gtk_container_get_children (GTK_CONTAINER (container));
  for (GList *c = children; c != NULL; c = c->next)
    gtk_widget_destroy (GTK_WIDGET (c->data));
  g_list_free (children);
}

/* Strip HTML tags (e.g. <a href="...">) and decode common entities from notification text */
static gchar *
strip_notif_html (const gchar *input)
{
  if (input == NULL || input[0] == '\0')
    return g_strdup ("");

  GString *out = g_string_sized_new (strlen (input));
  gboolean in_tag = FALSE;

  for (const gchar *p = input; *p != '\0'; p++)
    {
      if (*p == '<')
        {
          in_tag = TRUE;
          continue;
        }
      if (*p == '>')
        {
          in_tag = FALSE;
          continue;
        }
      if (in_tag)
        continue;

      if (*p == '&')
        {
          if (g_str_has_prefix (p, "&amp;"))       { g_string_append_c (out, '&');  p += 4; continue; }
          if (g_str_has_prefix (p, "&lt;"))        { g_string_append_c (out, '<');  p += 3; continue; }
          if (g_str_has_prefix (p, "&gt;"))        { g_string_append_c (out, '>');  p += 3; continue; }
          if (g_str_has_prefix (p, "&quot;"))      { g_string_append_c (out, '"');  p += 5; continue; }
          if (g_str_has_prefix (p, "&apos;"))      { g_string_append_c (out, '\''); p += 5; continue; }
          if (g_str_has_prefix (p, "&#39;"))       { g_string_append_c (out, '\''); p += 4; continue; }
          if (g_str_has_prefix (p, "&nbsp;"))      { g_string_append_c (out, ' ');  p += 5; continue; }
        }

      if (*p == '\r' || *p == '\n' || *p == '\t')
        {
          if (out->len > 0 && out->str[out->len - 1] != ' ')
            g_string_append_c (out, ' ');
        }
      else
        {
          g_string_append_c (out, *p);
        }
    }

  g_strstrip (out->str);
  return g_string_free (out, FALSE);
}

static void
sync_dnd_button_ui (Taskbar *tb)
{
  if (tb == NULL || tb->dnd_btn == NULL)
    return;

  GtkStyleContext *ctx = gtk_widget_get_style_context (tb->dnd_btn);
  if (tb->dnd_enabled)
    {
      gtk_style_context_add_class (ctx, "active");
      gtk_widget_set_tooltip_text (tb->dnd_btn, "Do not disturb: On");
    }
  else
    {
      gtk_style_context_remove_class (ctx, "active");
      gtk_widget_set_tooltip_text (tb->dnd_btn, "Do not disturb: Off");
    }
}

static void
set_dnd_state (Taskbar *tb, gboolean enabled)
{
  tb->dnd_enabled = enabled;
  sync_dnd_button_ui (tb);
  gchar *cmd = g_strdup_printf ("xfconf-query -c xfce4-notifyd -p /do-not-disturb -n -t bool -s %s",
                                enabled ? "true" : "false");
  g_spawn_command_line_async (cmd, NULL);
  g_free (cmd);
}

static void
refresh_dnd_state (Taskbar *tb)
{
  gchar *out = NULL;
  gboolean enabled = FALSE;
  if (g_spawn_command_line_sync ("xfconf-query -c xfce4-notifyd -p /do-not-disturb", &out, NULL, NULL, NULL) && out != NULL)
    {
      g_strstrip (out);
      enabled = (g_ascii_strcasecmp (out, "true") == 0);
      g_free (out);
    }
  tb->dnd_enabled = enabled;
  sync_dnd_button_ui (tb);
}

static void
on_dnd_btn_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  set_dnd_state (tb, !tb->dnd_enabled);
}

static void
add_notif_card (GtkWidget *list, const gchar *summary, const gchar *body)
{
  gchar *clean_sum = strip_notif_html (summary);
  gchar *clean_body = strip_notif_html (body);

  GtkWidget *card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 3);
  gtk_style_context_add_class (gtk_widget_get_style_context (card), "notif-card");

  GtkWidget *s_lbl = gtk_label_new (clean_sum[0] ? clean_sum : "Notification");
  gtk_style_context_add_class (gtk_widget_get_style_context (s_lbl), "notif-summary");
  gtk_label_set_xalign (GTK_LABEL (s_lbl), 0.0f);
  gtk_label_set_line_wrap (GTK_LABEL (s_lbl), TRUE);
  gtk_label_set_line_wrap_mode (GTK_LABEL (s_lbl), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_max_width_chars (GTK_LABEL (s_lbl), 38);
  gtk_box_pack_start (GTK_BOX (card), s_lbl, FALSE, FALSE, 0);

  if (clean_body[0] != '\0')
    {
      GtkWidget *b_lbl = gtk_label_new (clean_body);
      gtk_style_context_add_class (gtk_widget_get_style_context (b_lbl), "notif-body");
      gtk_label_set_xalign (GTK_LABEL (b_lbl), 0.0f);
      gtk_label_set_line_wrap (GTK_LABEL (b_lbl), TRUE);
      gtk_label_set_line_wrap_mode (GTK_LABEL (b_lbl), PANGO_WRAP_WORD_CHAR);
      gtk_label_set_max_width_chars (GTK_LABEL (b_lbl), 38);
      gtk_box_pack_start (GTK_BOX (card), b_lbl, FALSE, FALSE, 0);
    }

  gtk_box_pack_start (GTK_BOX (list), card, FALSE, FALSE, 0);
  g_free (clean_sum);
  g_free (clean_body);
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

  if (tb->notif_clear_btn != NULL)
    {
      if (count > 0)
        gtk_widget_show (tb->notif_clear_btn);
      else
        gtk_widget_hide (tb->notif_clear_btn);
    }

  if (count == 0)
    {
      GtkWidget *empty = gtk_label_new ("No new notifications");
      gtk_style_context_add_class (gtk_widget_get_style_context (empty), "notif-empty");
      gtk_widget_set_halign (empty, GTK_ALIGN_CENTER);
      gtk_widget_set_valign (empty, GTK_ALIGN_CENTER);
      gtk_widget_set_vexpand (empty, TRUE);
      gtk_box_pack_start (GTK_BOX (tb->notif_list), empty, TRUE, TRUE, 0);
    }

  gtk_widget_show_all (tb->notif_list);
}

static void reposition_notif_cal_window (Taskbar *tb);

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
  if (tb->notif_win != NULL && gtk_widget_get_visible (tb->notif_win))
    reposition_notif_cal_window (tb);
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
reposition_notif_cal_window (Taskbar *tb)
{
  if (tb == NULL || tb->notif_win == NULL || tb->notif_outer == NULL)
    return;

  GdkDisplay *display = gdk_display_get_default ();
  GdkMonitor *monitor = gdk_display_get_primary_monitor (display);
  if (monitor == NULL)
    monitor = gdk_display_get_monitor (display, 0);
  GdkRectangle geom = { 0, 0, 1920, 1080 };
  if (monitor != NULL)
    gdk_monitor_get_geometry (monitor, &geom);

  gint max_h = MAX (300, geom.height - BAR_HEIGHT - BOTTOM_GAP - 22);
  GtkRequisition nat;
  gtk_widget_get_preferred_size (tb->notif_outer, NULL, &nat);
  gint win_w = MAX (NOTIF_WIDTH, nat.width);
  gint win_h = CLAMP (nat.height, 120, max_h);
  gtk_window_resize (GTK_WINDOW (tb->notif_win), win_w, win_h);

  gint nx = geom.x + geom.width - win_w - 12;
  gint ny = geom.y + geom.height - BAR_HEIGHT - BOTTOM_GAP - win_h - 10;
  if (ny < geom.y + 10)
    ny = geom.y + 10;

  gtk_window_move (GTK_WINDOW (tb->notif_win), nx, ny);
}

static void
update_cal_live_clock (Taskbar *tb)
{
  if (tb == NULL || tb->cal_time_lbl == NULL)
    return;

  time_t now = time (NULL);
  struct tm *tm = localtime (&now);
  if (tm == NULL)
    return;

  int hour12 = tm->tm_hour % 12;
  if (hour12 == 0)
    hour12 = 12;

  gchar *tstr = g_strdup_printf ("%d:%02d:%02d", hour12, tm->tm_min, tm->tm_sec);
  gtk_label_set_text (GTK_LABEL (tb->cal_time_lbl), tstr);
  g_free (tstr);

  gtk_label_set_text (GTK_LABEL (tb->cal_ampm_lbl), tm->tm_hour >= 12 ? "PM" : "AM");

  char month_buf[32], wday_buf[32];
  strftime (wday_buf, sizeof (wday_buf), "%A", tm);
  strftime (month_buf, sizeof (month_buf), "%B", tm);
  gchar *dstr = g_strdup_printf ("%s, %s %d", wday_buf, month_buf, tm->tm_mday);
  gtk_label_set_text (GTK_LABEL (tb->cal_date_lbl), dstr);
  g_free (dstr);
}

static gboolean
on_cal_clock_tick (gpointer user_data)
{
  Taskbar *tb = user_data;
  if (tb == NULL || tb->notif_win == NULL || !gtk_widget_get_visible (tb->notif_win))
    {
      if (tb != NULL)
        tb->cal_tick_id = 0;
      return G_SOURCE_REMOVE;
    }
  update_cal_live_clock (tb);
  return G_SOURCE_CONTINUE;
}

static void
on_notif_win_hide (GtkWidget *widget, gpointer user_data)
{
  (void) widget;
  Taskbar *tb = user_data;
  if (tb != NULL && tb->cal_tick_id != 0)
    {
      g_source_remove (tb->cal_tick_id);
      tb->cal_tick_id = 0;
    }
}

static void rebuild_calendar_grid (Taskbar *tb);

static void
on_cal_day_clicked (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = user_data;
  gint y = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (btn), "cal-y"));
  gint m = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (btn), "cal-m"));
  gint d = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (btn), "cal-d"));

  tb->cal_year = y;
  tb->cal_month = m;
  tb->cal_sel_year = y;
  tb->cal_sel_month = m;
  tb->cal_sel_day = d;
  rebuild_calendar_grid (tb);
}

static void
on_cal_prev_month (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  tb->cal_month--;
  if (tb->cal_month < 1)
    {
      tb->cal_month = 12;
      tb->cal_year--;
    }
  rebuild_calendar_grid (tb);
}

static void
on_cal_next_month (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  tb->cal_month++;
  if (tb->cal_month > 12)
    {
      tb->cal_month = 1;
      tb->cal_year++;
    }
  rebuild_calendar_grid (tb);
}

static void
on_cal_jump_today (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  time_t now = time (NULL);
  struct tm *tm = localtime (&now);
  if (tm == NULL)
    return;
  tb->cal_year = tm->tm_year + 1900;
  tb->cal_month = tm->tm_mon + 1;
  tb->cal_sel_year = tb->cal_year;
  tb->cal_sel_month = tb->cal_month;
  tb->cal_sel_day = tm->tm_mday;
  rebuild_calendar_grid (tb);
}

static void
rebuild_calendar_grid (Taskbar *tb)
{
  if (tb == NULL || tb->cal_grid == NULL)
    return;

  static const gchar *month_names[12] = {
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December"
  };
  static const gchar *day_names[7] = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" };

  gchar *mhdr = g_strdup_printf ("%s %d", month_names[CLAMP (tb->cal_month - 1, 0, 11)], tb->cal_year);
  gtk_label_set_text (GTK_LABEL (tb->cal_month_lbl), mhdr);
  g_free (mhdr);

  clear_container (tb->cal_grid);

  for (int c = 0; c < 7; c++)
    {
      GtkWidget *dlbl = gtk_label_new (day_names[c]);
      gtk_style_context_add_class (gtk_widget_get_style_context (dlbl), "cal-weekday");
      gtk_grid_attach (GTK_GRID (tb->cal_grid), dlbl, c, 0, 1, 1);
    }

  time_t now = time (NULL);
  struct tm *tm = localtime (&now);
  gint today_y = tm ? (tm->tm_year + 1900) : tb->cal_year;
  gint today_m = tm ? (tm->tm_mon + 1) : tb->cal_month;
  gint today_d = tm ? tm->tm_mday : 1;

  GDate first;
  g_date_set_dmy (&first, 1, (GDateMonth) tb->cal_month, (GDateYear) tb->cal_year);
  GDateWeekday wd = g_date_get_weekday (&first);
  int start_col = (wd == G_DATE_SUNDAY) ? 0 : (int) wd;
  int days_in_month = (int) g_date_get_days_in_month ((GDateMonth) tb->cal_month, (GDateYear) tb->cal_year);

  int prev_m = tb->cal_month - 1;
  int prev_y = tb->cal_year;
  if (prev_m < 1) { prev_m = 12; prev_y--; }
  int days_in_prev = (int) g_date_get_days_in_month ((GDateMonth) prev_m, (GDateYear) prev_y);

  int next_m = tb->cal_month + 1;
  int next_y = tb->cal_year;
  if (next_m > 12) { next_m = 1; next_y++; }

  for (int idx = 0; idx < 42; idx++)
    {
      int row = 1 + (idx / 7);
      int col = idx % 7;
      int cell_y, cell_m, cell_d;
      gboolean other_month = FALSE;

      if (idx < start_col)
        {
          cell_y = prev_y;
          cell_m = prev_m;
          cell_d = days_in_prev - start_col + idx + 1;
          other_month = TRUE;
        }
      else if (idx < start_col + days_in_month)
        {
          cell_y = tb->cal_year;
          cell_m = tb->cal_month;
          cell_d = idx - start_col + 1;
        }
      else
        {
          cell_y = next_y;
          cell_m = next_m;
          cell_d = idx - (start_col + days_in_month) + 1;
          other_month = TRUE;
        }

      gchar *num = g_strdup_printf ("%d", cell_d);
      GtkWidget *dbtn = gtk_button_new_with_label (num);
      g_free (num);
      gtk_button_set_relief (GTK_BUTTON (dbtn), GTK_RELIEF_NONE);
      gtk_widget_set_halign (dbtn, GTK_ALIGN_CENTER);
      gtk_widget_set_valign (dbtn, GTK_ALIGN_CENTER);

      GtkStyleContext *dctx = gtk_widget_get_style_context (dbtn);
      gtk_style_context_add_class (dctx, "cal-day-btn");
      if (other_month)
        gtk_style_context_add_class (dctx, "other-month");
      if (cell_y == today_y && cell_m == today_m && cell_d == today_d)
        gtk_style_context_add_class (dctx, "today");
      else if (cell_y == tb->cal_sel_year && cell_m == tb->cal_sel_month && cell_d == tb->cal_sel_day)
        gtk_style_context_add_class (dctx, "selected");

      g_object_set_data (G_OBJECT (dbtn), "cal-y", GINT_TO_POINTER (cell_y));
      g_object_set_data (G_OBJECT (dbtn), "cal-m", GINT_TO_POINTER (cell_m));
      g_object_set_data (G_OBJECT (dbtn), "cal-d", GINT_TO_POINTER (cell_d));
      g_signal_connect (dbtn, "clicked", G_CALLBACK (on_cal_day_clicked), tb);

      gtk_grid_attach (GTK_GRID (tb->cal_grid), dbtn, col, row, 1, 1);
    }

  gtk_widget_show_all (tb->cal_grid);
}

static void
on_cal_toggle_collapse (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  tb->cal_collapsed = !tb->cal_collapsed;

  if (tb->cal_collapsed)
    {
      gtk_widget_hide (tb->cal_body_box);
      gtk_button_set_image (GTK_BUTTON (tb->cal_toggle_btn),
                            gtk_image_new_from_icon_name ("pan-up-symbolic", GTK_ICON_SIZE_MENU));
    }
  else
    {
      gtk_widget_show_all (tb->cal_body_box);
      gtk_button_set_image (GTK_BUTTON (tb->cal_toggle_btn),
                            gtk_image_new_from_icon_name ("pan-down-symbolic", GTK_ICON_SIZE_MENU));
    }
  reposition_notif_cal_window (tb);
}

static void
update_focus_ui (Taskbar *tb)
{
  if (tb == NULL || tb->focus_dur_lbl == NULL)
    return;

  if (tb->focus_running)
    {
      gint mins = tb->focus_remaining_sec / 60;
      gint secs = tb->focus_remaining_sec % 60;
      gchar *markup = g_strdup_printf ("<b>%02d:%02d</b> left", mins, secs);
      gtk_label_set_markup (GTK_LABEL (tb->focus_dur_lbl), markup);
      g_free (markup);

      gtk_widget_set_sensitive (tb->focus_minus_btn, FALSE);
      gtk_widget_set_sensitive (tb->focus_plus_btn, FALSE);
      gtk_button_set_label (GTK_BUTTON (tb->focus_start_btn), "■  End");
      gtk_style_context_add_class (gtk_widget_get_style_context (tb->focus_start_btn), "active");
    }
  else
    {
      gchar *markup = g_strdup_printf ("<b>%d</b> mins", tb->focus_minutes);
      gtk_label_set_markup (GTK_LABEL (tb->focus_dur_lbl), markup);
      g_free (markup);

      gtk_widget_set_sensitive (tb->focus_minus_btn, tb->focus_minutes > 5);
      gtk_widget_set_sensitive (tb->focus_plus_btn, tb->focus_minutes < 120);
      gtk_button_set_label (GTK_BUTTON (tb->focus_start_btn), "▶  Focus");
      gtk_style_context_remove_class (gtk_widget_get_style_context (tb->focus_start_btn), "active");
    }
}

static void
stop_focus_session (Taskbar *tb, gboolean completed)
{
  if (tb->focus_timer_id != 0)
    {
      g_source_remove (tb->focus_timer_id);
      tb->focus_timer_id = 0;
    }
  tb->focus_running = FALSE;
  tb->focus_remaining_sec = 0;
  set_dnd_state (tb, tb->focus_prev_dnd);
  update_focus_ui (tb);

  if (completed)
    g_spawn_command_line_async ("notify-send 'Focus session complete' 'Your focus timer has finished.'", NULL);
}

static gboolean
on_focus_tick (gpointer user_data)
{
  Taskbar *tb = user_data;
  if (!tb->focus_running)
    {
      tb->focus_timer_id = 0;
      return G_SOURCE_REMOVE;
    }

  tb->focus_remaining_sec--;
  if (tb->focus_remaining_sec <= 0)
    {
      stop_focus_session (tb, TRUE);
      return G_SOURCE_REMOVE;
    }

  update_focus_ui (tb);
  return G_SOURCE_CONTINUE;
}

static void
on_focus_minus (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  if (!tb->focus_running && tb->focus_minutes > 5)
    {
      tb->focus_minutes -= 5;
      update_focus_ui (tb);
    }
}

static void
on_focus_plus (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  if (!tb->focus_running && tb->focus_minutes < 120)
    {
      tb->focus_minutes += 5;
      update_focus_ui (tb);
    }
}

static void
on_focus_start_toggle (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  if (tb->focus_running)
    {
      stop_focus_session (tb, FALSE);
      return;
    }

  tb->focus_prev_dnd = tb->dnd_enabled;
  tb->focus_running = TRUE;
  tb->focus_remaining_sec = tb->focus_minutes * 60;
  set_dnd_state (tb, TRUE);
  update_focus_ui (tb);
  if (tb->focus_timer_id != 0)
    g_source_remove (tb->focus_timer_id);
  tb->focus_timer_id = g_timeout_add_seconds (1, on_focus_tick, tb);
}

static void
build_notif_cal_window (Taskbar *tb)
{
  tb->focus_minutes = 30;
  tb->cal_collapsed = FALSE;

  tb->notif_win = gtk_window_new (GTK_WINDOW_TOPLEVEL);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->notif_win), "notif-cal-window");
  gtk_window_set_decorated (GTK_WINDOW (tb->notif_win), FALSE);
  gtk_window_set_skip_taskbar_hint (GTK_WINDOW (tb->notif_win), TRUE);
  gtk_window_set_skip_pager_hint (GTK_WINDOW (tb->notif_win), TRUE);
  gtk_window_set_keep_above (GTK_WINDOW (tb->notif_win), TRUE);
  gtk_window_set_type_hint (GTK_WINDOW (tb->notif_win), GDK_WINDOW_TYPE_HINT_DIALOG);

  GdkScreen *gs = gtk_widget_get_screen (tb->notif_win);
  GdkVisual *vis = gdk_screen_get_rgba_visual (gs);
  if (vis != NULL)
    gtk_widget_set_visual (tb->notif_win, vis);
  gtk_widget_set_app_paintable (tb->notif_win, TRUE);

  /* Transparent outer wrapper holding two separate Win11 cards */
  tb->notif_outer = gtk_box_new (GTK_ORIENTATION_VERTICAL, 12);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->notif_outer), "notif-cal-stack");
  gtk_widget_set_size_request (tb->notif_outer, NOTIF_WIDTH, -1);
  gtk_container_add (GTK_CONTAINER (tb->notif_win), tb->notif_outer);

  /* ===== CARD 1: NOTIFICATIONS ===== */
  GtkWidget *notif_card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  gtk_style_context_add_class (gtk_widget_get_style_context (notif_card), "notif-panel-card");

  GtkWidget *nhdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_style_context_add_class (gtk_widget_get_style_context (nhdr), "notif-panel-hdr");

  GtkWidget *ntitle = gtk_label_new ("Notifications");
  gtk_style_context_add_class (gtk_widget_get_style_context (ntitle), "notif-panel-title");
  gtk_label_set_xalign (GTK_LABEL (ntitle), 0.0f);

  tb->notif_clear_btn = gtk_button_new_with_label ("Clear all");
  gtk_button_set_relief (GTK_BUTTON (tb->notif_clear_btn), GTK_RELIEF_NONE);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->notif_clear_btn), "notif-clear-btn");
  gtk_widget_set_no_show_all (tb->notif_clear_btn, TRUE);
  g_signal_connect (tb->notif_clear_btn, "clicked", G_CALLBACK (on_clear_notifs_clicked), tb);

  tb->dnd_btn = gtk_button_new ();
  gtk_button_set_relief (GTK_BUTTON (tb->dnd_btn), GTK_RELIEF_NONE);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->dnd_btn), "notif-icon-btn");
  GtkWidget *dnd_img = gtk_image_new_from_icon_name ("notifications-disabled-symbolic", GTK_ICON_SIZE_MENU);
  gtk_image_set_pixel_size (GTK_IMAGE (dnd_img), 15);
  gtk_container_add (GTK_CONTAINER (tb->dnd_btn), dnd_img);
  g_signal_connect (tb->dnd_btn, "clicked", G_CALLBACK (on_dnd_btn_clicked), tb);

  gtk_box_pack_start (GTK_BOX (nhdr), ntitle, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (nhdr), tb->dnd_btn, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (nhdr), tb->notif_clear_btn, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (notif_card), nhdr, FALSE, FALSE, 0);

  GtkWidget *nscroll = gtk_scrolled_window_new (NULL, NULL);
  gtk_style_context_add_class (gtk_widget_get_style_context (nscroll), "notif-scroll");
  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (nscroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_height (GTK_SCROLLED_WINDOW (nscroll), TRUE);
  gtk_scrolled_window_set_min_content_height (GTK_SCROLLED_WINDOW (nscroll), 340);
  gtk_scrolled_window_set_max_content_height (GTK_SCROLLED_WINDOW (nscroll), 430);

  tb->notif_list = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->notif_list), "notif-list-box");
  gtk_container_add (GTK_CONTAINER (nscroll), tb->notif_list);
  gtk_box_pack_start (GTK_BOX (notif_card), nscroll, TRUE, TRUE, 0);

  gtk_box_pack_start (GTK_BOX (tb->notif_outer), notif_card, TRUE, TRUE, 0);

  /* ===== CARD 2: CLOCK + CALENDAR + FOCUS ===== */
  GtkWidget *cal_card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_style_context_add_class (gtk_widget_get_style_context (cal_card), "cal-panel-card");

  /* Top header band: Live time + date + collapse chevron */
  GtkWidget *cal_hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_style_context_add_class (gtk_widget_get_style_context (cal_hdr), "cal-header-band");

  GtkWidget *date_jump_btn = gtk_button_new ();
  gtk_button_set_relief (GTK_BUTTON (date_jump_btn), GTK_RELIEF_NONE);
  gtk_style_context_add_class (gtk_widget_get_style_context (date_jump_btn), "cal-clock-jump-btn");
  g_signal_connect (date_jump_btn, "clicked", G_CALLBACK (on_cal_jump_today), tb);

  GtkWidget *clock_vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget *time_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);

  tb->cal_time_lbl = gtk_label_new ("");
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->cal_time_lbl), "cal-big-time");
  gtk_widget_set_valign (tb->cal_time_lbl, GTK_ALIGN_BASELINE);

  tb->cal_ampm_lbl = gtk_label_new ("");
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->cal_ampm_lbl), "cal-ampm");
  gtk_widget_set_valign (tb->cal_ampm_lbl, GTK_ALIGN_BASELINE);

  gtk_box_pack_start (GTK_BOX (time_row), tb->cal_time_lbl, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (time_row), tb->cal_ampm_lbl, FALSE, FALSE, 0);

  tb->cal_date_lbl = gtk_label_new ("");
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->cal_date_lbl), "cal-date-sub");
  gtk_label_set_xalign (GTK_LABEL (tb->cal_date_lbl), 0.0f);

  gtk_box_pack_start (GTK_BOX (clock_vbox), time_row, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (clock_vbox), tb->cal_date_lbl, FALSE, FALSE, 0);
  gtk_container_add (GTK_CONTAINER (date_jump_btn), clock_vbox);

  tb->cal_toggle_btn = gtk_button_new_from_icon_name ("pan-down-symbolic", GTK_ICON_SIZE_MENU);
  gtk_button_set_relief (GTK_BUTTON (tb->cal_toggle_btn), GTK_RELIEF_NONE);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->cal_toggle_btn), "notif-icon-btn");
  gtk_widget_set_valign (tb->cal_toggle_btn, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text (tb->cal_toggle_btn, "Show or hide calendar");
  g_signal_connect (tb->cal_toggle_btn, "clicked", G_CALLBACK (on_cal_toggle_collapse), tb);

  gtk_box_pack_start (GTK_BOX (cal_hdr), date_jump_btn, TRUE, TRUE, 0);
  gtk_box_pack_end (GTK_BOX (cal_hdr), tb->cal_toggle_btn, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (cal_card), cal_hdr, FALSE, FALSE, 0);

  /* Collapsible Calendar body */
  tb->cal_body_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->cal_body_box), "cal-body-section");

  GtkWidget *nav_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  tb->cal_month_lbl = gtk_label_new ("");
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->cal_month_lbl), "cal-month-title");
  gtk_label_set_xalign (GTK_LABEL (tb->cal_month_lbl), 0.0f);

  GtkWidget *prev_btn = gtk_button_new_from_icon_name ("pan-up-symbolic", GTK_ICON_SIZE_MENU);
  gtk_button_set_relief (GTK_BUTTON (prev_btn), GTK_RELIEF_NONE);
  gtk_style_context_add_class (gtk_widget_get_style_context (prev_btn), "cal-nav-btn");
  g_signal_connect (prev_btn, "clicked", G_CALLBACK (on_cal_prev_month), tb);

  GtkWidget *next_btn = gtk_button_new_from_icon_name ("pan-down-symbolic", GTK_ICON_SIZE_MENU);
  gtk_button_set_relief (GTK_BUTTON (next_btn), GTK_RELIEF_NONE);
  gtk_style_context_add_class (gtk_widget_get_style_context (next_btn), "cal-nav-btn");
  g_signal_connect (next_btn, "clicked", G_CALLBACK (on_cal_next_month), tb);

  gtk_box_pack_start (GTK_BOX (nav_row), tb->cal_month_lbl, TRUE, TRUE, 0);
  gtk_box_pack_end (GTK_BOX (nav_row), next_btn, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (nav_row), prev_btn, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (tb->cal_body_box), nav_row, FALSE, FALSE, 0);

  tb->cal_grid = gtk_grid_new ();
  gtk_grid_set_column_homogeneous (GTK_GRID (tb->cal_grid), TRUE);
  gtk_grid_set_row_homogeneous (GTK_GRID (tb->cal_grid), TRUE);
  gtk_grid_set_row_spacing (GTK_GRID (tb->cal_grid), 4);
  gtk_grid_set_column_spacing (GTK_GRID (tb->cal_grid), 2);
  gtk_box_pack_start (GTK_BOX (tb->cal_body_box), tb->cal_grid, FALSE, FALSE, 0);

  gtk_box_pack_start (GTK_BOX (cal_card), tb->cal_body_box, FALSE, FALSE, 0);

  /* Focus footer band (matches Quick Settings footer) */
  GtkWidget *focus_bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_style_context_add_class (gtk_widget_get_style_context (focus_bar), "cal-focus-footer");

  tb->focus_minus_btn = gtk_button_new_with_label ("−");
  gtk_button_set_relief (GTK_BUTTON (tb->focus_minus_btn), GTK_RELIEF_NONE);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->focus_minus_btn), "cal-focus-step-btn");
  g_signal_connect (tb->focus_minus_btn, "clicked", G_CALLBACK (on_focus_minus), tb);

  tb->focus_dur_lbl = gtk_label_new ("");
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->focus_dur_lbl), "cal-focus-dur");

  tb->focus_plus_btn = gtk_button_new_with_label ("+");
  gtk_button_set_relief (GTK_BUTTON (tb->focus_plus_btn), GTK_RELIEF_NONE);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->focus_plus_btn), "cal-focus-step-btn");
  g_signal_connect (tb->focus_plus_btn, "clicked", G_CALLBACK (on_focus_plus), tb);

  tb->focus_start_btn = gtk_button_new_with_label ("▶  Focus");
  gtk_button_set_relief (GTK_BUTTON (tb->focus_start_btn), GTK_RELIEF_NONE);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->focus_start_btn), "cal-focus-start-btn");
  g_signal_connect (tb->focus_start_btn, "clicked", G_CALLBACK (on_focus_start_toggle), tb);

  gtk_box_pack_start (GTK_BOX (focus_bar), tb->focus_minus_btn, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (focus_bar), tb->focus_dur_lbl, FALSE, FALSE, 0);
  gtk_box_pack_start (GTK_BOX (focus_bar), tb->focus_plus_btn, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (focus_bar), tb->focus_start_btn, FALSE, FALSE, 0);
  gtk_box_pack_end (GTK_BOX (cal_card), focus_bar, FALSE, FALSE, 0);

  gtk_box_pack_start (GTK_BOX (tb->notif_outer), cal_card, FALSE, FALSE, 0);

  g_signal_connect (tb->notif_win, "focus-out-event", G_CALLBACK (on_popup_focus_out), tb);
  g_signal_connect (tb->notif_win, "key-press-event", G_CALLBACK (on_popup_key_press), tb);
  g_signal_connect (tb->notif_win, "hide", G_CALLBACK (on_notif_win_hide), tb);

  update_focus_ui (tb);
}

static void
on_clock_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  hide_stale_tooltips (tb);
  hide_hover_preview (tb);

  if (tb->notif_win == NULL)
    build_notif_cal_window (tb);

  if (gtk_widget_get_visible (tb->notif_win))
    {
      gtk_widget_hide (tb->notif_win);
      return;
    }

  if (tb->start_menu != NULL)
    gtk_widget_hide (tb->start_menu);
  if (tb->kbd_win != NULL)
    gtk_widget_hide (tb->kbd_win);
  if (tb->task_view_win != NULL)
    gtk_widget_hide (tb->task_view_win);

  time_t now = time (NULL);
  struct tm *tm = localtime (&now);
  if (tm != NULL)
    {
      tb->cal_year = tm->tm_year + 1900;
      tb->cal_month = tm->tm_mon + 1;
      tb->cal_sel_year = tb->cal_year;
      tb->cal_sel_month = tb->cal_month;
      tb->cal_sel_day = tm->tm_mday;
    }

  refresh_dnd_state (tb);
  populate_notifications (tb);
  update_cal_live_clock (tb);
  rebuild_calendar_grid (tb);
  update_focus_ui (tb);

  gtk_widget_show_all (tb->notif_win);
  if (tb->cal_collapsed)
    gtk_widget_hide (tb->cal_body_box);
  else
    gtk_widget_show_all (tb->cal_body_box);

  reposition_notif_cal_window (tb);
  gtk_window_present (GTK_WINDOW (tb->notif_win));

  if (tb->cal_tick_id == 0)
    tb->cal_tick_id = g_timeout_add_seconds (1, on_cal_clock_tick, tb);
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
  hide_stale_tooltips ((Taskbar *) user_data);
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
hide_task_view (Taskbar *tb)
{
  if (tb == NULL)
    return;
  if (tb->tv_refresh_id != 0)
    {
      g_source_remove (tb->tv_refresh_id);
      tb->tv_refresh_id = 0;
    }
  if (tb->task_view_win != NULL)
    gtk_widget_hide (tb->task_view_win);
}

static cairo_surface_t *
ensure_tv_wallpaper (Taskbar *tb)
{
  gint sf = get_taskbar_scale (tb);
  gint pw = TV_WS_W * sf;
  gint ph = TV_WS_H * sf;

  if (tb->tv_wallpaper != NULL &&
      cairo_image_surface_get_width (tb->tv_wallpaper) == pw &&
      cairo_image_surface_get_height (tb->tv_wallpaper) == ph)
    return tb->tv_wallpaper;

  if (tb->tv_wallpaper != NULL)
    {
      cairo_surface_destroy (tb->tv_wallpaper);
      tb->tv_wallpaper = NULL;
    }

  const gchar *paths[] = {
    "/usr/share/backgrounds/kali/win11-bloom-dark-4k.jpg",
    "/usr/share/backgrounds/kali/win11-bloom-dark.jpg",
    NULL
  };
  for (int i = 0; paths[i] != NULL; i++)
    {
      if (g_file_test (paths[i], G_FILE_TEST_IS_REGULAR))
        {
          GdkPixbuf *pix = gdk_pixbuf_new_from_file_at_scale (paths[i], pw * 2, ph * 2, FALSE, NULL);
          if (pix != NULL)
            {
              gint iw = gdk_pixbuf_get_width (pix);
              gint ih = gdk_pixbuf_get_height (pix);
              cairo_surface_t *tmp = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, iw, ih);
              cairo_t *tcr = cairo_create (tmp);
              gdk_cairo_set_source_pixbuf (tcr, pix, 0.0, 0.0);
              cairo_paint (tcr);
              cairo_destroy (tcr);
              g_object_unref (pix);

              tb->tv_wallpaper = scale_surface_crisp (tmp, iw, ih, pw, ph);
              cairo_surface_destroy (tmp);
              if (tb->tv_wallpaper != NULL)
                break;
            }
        }
    }
  return tb->tv_wallpaper;
}

static cairo_surface_t *
build_workspace_preview_surface (Taskbar *tb, WnckWorkspace *ws, const GdkRectangle *geom)
{
  gint sf = get_taskbar_scale (tb);
  gint pw = TV_WS_W * sf;
  gint ph = TV_WS_H * sf;
  double rad = 7.0 * (double) sf;

  cairo_surface_t *surf = cairo_image_surface_create (CAIRO_FORMAT_ARGB32, pw, ph);
  cairo_t *cr = cairo_create (surf);

  cairo_rounded_rect (cr, 0.0, 0.0, (double) pw, (double) ph, rad);
  cairo_clip (cr);

  cairo_surface_t *wp = ensure_tv_wallpaper (tb);
  if (wp != NULL)
    {
      cairo_set_source_surface (cr, wp, 0.0, 0.0);
      cairo_paint (cr);
    }
  else
    {
      cairo_pattern_t *grad = cairo_pattern_create_linear (0.0, 0.0, (double) pw, (double) ph);
      cairo_pattern_add_color_stop_rgb (grad, 0.0, 0.07, 0.14, 0.28);
      cairo_pattern_add_color_stop_rgb (grad, 1.0, 0.16, 0.26, 0.46);
      cairo_set_source (cr, grad);
      cairo_paint (cr);
      cairo_pattern_destroy (grad);
    }

  double sx = (geom->width > 0) ? ((double) pw / (double) geom->width) : 0.1;
  double sy = (geom->height > 0) ? ((double) ph / (double) geom->height) : 0.1;

  for (GList *l = wnck_screen_get_windows_stacked (tb->screen); l != NULL; l = l->next)
    {
      WnckWindow *win = WNCK_WINDOW (l->data);
      if (!should_show_window (win) || wnck_window_is_minimized (win))
        continue;
      WnckWorkspace *wws = wnck_window_get_workspace (win);
      if (wws != ws && !wnck_window_is_pinned (win))
        continue;

      int wx = 0, wy = 0, ww = 0, wh = 0;
      wnck_window_get_geometry (win, &wx, &wy, &ww, &wh);
      gint rx = (gint) ((double) (wx - geom->x) * sx);
      gint ry = (gint) ((double) (wy - geom->y) * sy);
      gint rw = (gint) ((double) ww * sx + 0.5);
      gint rh = (gint) ((double) wh * sy + 0.5);
      if (rw < 8 * sf || rh < 8 * sf)
        continue;

      double wrad = 3.0 * (double) sf;
      cairo_rounded_rect (cr, rx + sf, ry + 2 * sf, (double) rw, (double) rh, wrad);
      cairo_set_source_rgba (cr, 0.0, 0.0, 0.0, 0.42);
      cairo_fill (cr);

      cairo_save (cr);
      cairo_rounded_rect (cr, (double) rx, (double) ry, (double) rw, (double) rh, wrad);
      cairo_clip (cr);

      cairo_surface_t *cached = g_hash_table_lookup (tb->thumb_cache, win);
      if (cached != NULL && rw >= 14 * sf && rh >= 12 * sf)
        {
          gint cw = cairo_image_surface_get_width (cached);
          gint ch = cairo_image_surface_get_height (cached);
          cairo_surface_t *sc = scale_surface_crisp (cached, cw, ch, rw, rh);
          if (sc != NULL)
            {
              cairo_set_source_surface (cr, sc, (double) rx, (double) ry);
              cairo_paint (cr);
              cairo_surface_destroy (sc);
            }
        }
      else
        {
          cairo_set_source_rgba (cr, 0.16, 0.18, 0.24, 0.94);
          cairo_paint (cr);
          GdkPixbuf *icon = wnck_window_get_mini_icon (win);
          if (icon != NULL && rw >= 16 * sf && rh >= 16 * sf)
            {
              gint isz = 14 * sf;
              GdkPixbuf *sc = gdk_pixbuf_scale_simple (icon, isz, isz, GDK_INTERP_HYPER);
              if (sc != NULL)
                {
                  gdk_cairo_set_source_pixbuf (cr, sc, rx + (rw - isz) / 2, ry + (rh - isz) / 2);
                  cairo_paint (cr);
                  g_object_unref (sc);
                }
            }
        }
      cairo_restore (cr);

      cairo_rounded_rect (cr, rx + 0.5 * sf, ry + 0.5 * sf,
                          MAX ((double) sf, (double) rw - (double) sf),
                          MAX ((double) sf, (double) rh - (double) sf), wrad);
      cairo_set_source_rgba (cr, 1.0, 1.0, 1.0, 0.28);
      cairo_set_line_width (cr, 0.9 * (double) sf);
      cairo_stroke (cr);
    }

  cairo_rounded_rect (cr, 0.5 * sf, 0.5 * sf, (double) pw - (double) sf, (double) ph - (double) sf, rad);
  cairo_set_source_rgba (cr, 1.0, 1.0, 1.0, 0.18);
  cairo_set_line_width (cr, (double) sf);
  cairo_stroke (cr);
  cairo_destroy (cr);

  cairo_surface_set_device_scale (surf, (double) sf, (double) sf);
  return surf;
}

static gboolean
on_tv_refresh_timeout (gpointer user_data)
{
  Taskbar *tb = user_data;
  tb->tv_refresh_id = 0;
  if (tb->task_view_win != NULL && gtk_widget_get_visible (tb->task_view_win))
    rebuild_task_view (tb, tb->tv_selected_ws);
  return G_SOURCE_REMOVE;
}

static void
schedule_tv_rebuild (Taskbar *tb, gint target_ws, guint delay_ms)
{
  if (tb == NULL)
    return;
  tb->tv_selected_ws = target_ws;
  if (tb->tv_refresh_id != 0)
    g_source_remove (tb->tv_refresh_id);
  tb->tv_refresh_id = g_timeout_add (delay_ms, on_tv_refresh_timeout, tb);
}

static void
on_tv_window_clicked (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  WnckWindow *win = WNCK_WINDOW (user_data);
  if (tb != NULL)
    hide_task_view (tb);

  if (tb != NULL && g_hash_table_contains (tb->win_to_group, win))
    {
      guint32 ts = gtk_get_current_event_time ();
      WnckWorkspace *ws = wnck_window_get_workspace (win);
      if (ws != NULL)
        wnck_workspace_activate (ws, ts);
      wnck_window_activate (win, ts);
    }
}

static void
on_tv_close_clicked (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  WnckWindow *win = WNCK_WINDOW (user_data);
  if (tb != NULL && g_hash_table_contains (tb->win_to_group, win))
    {
      wnck_window_close (win, gtk_get_current_event_time ());
      schedule_tv_rebuild (tb, tb->tv_selected_ws, 180);
    }
}

static gboolean
on_tv_card_button_press (GtkWidget *widget, GdkEventButton *ev, gpointer user_data)
{
  if (ev->button != GDK_BUTTON_MIDDLE)
    return FALSE;
  Taskbar *tb = g_object_get_data (G_OBJECT (widget), "taskbar");
  WnckWindow *win = WNCK_WINDOW (user_data);
  if (tb != NULL && g_hash_table_contains (tb->win_to_group, win))
    {
      wnck_window_close (win, ev->time);
      schedule_tv_rebuild (tb, tb->tv_selected_ws, 180);
    }
  return TRUE;
}

static void
populate_tv_windows (Taskbar *tb, gint ws_num)
{
  if (tb == NULL || tb->tv_windows_box == NULL)
    return;

  gtk_container_foreach (GTK_CONTAINER (tb->tv_windows_box), destroy_child_widget, NULL);

  wnck_screen_force_update (tb->screen);
  WnckWorkspace *target_ws = wnck_screen_get_workspace (tb->screen, ws_num);
  if (target_ws == NULL)
    target_ws = wnck_screen_get_active_workspace (tb->screen);
  WnckWindow *active = wnck_screen_get_active_window (tb->screen);

  GPtrArray *ws_wins = g_ptr_array_new ();
  for (GList *l = wnck_screen_get_windows (tb->screen); l != NULL; l = l->next)
    {
      WnckWindow *win = WNCK_WINDOW (l->data);
      if (!should_show_window (win))
        continue;
      WnckWorkspace *wws = wnck_window_get_workspace (win);
      if (target_ws != NULL && wws != target_ws && !wnck_window_is_pinned (win))
        continue;
      g_ptr_array_add (ws_wins, win);
    }

  if (ws_wins->len == 0)
    {
      gchar *msg = g_strdup_printf ("No open windows on Desktop %d", ws_num + 1);
      GtkWidget *empty = gtk_label_new (msg);
      g_free (msg);
      gtk_style_context_add_class (gtk_widget_get_style_context (empty), "tv-empty-label");
      gtk_widget_set_halign (empty, GTK_ALIGN_CENTER);
      gtk_widget_set_valign (empty, GTK_ALIGN_CENTER);
      gtk_box_pack_start (GTK_BOX (tb->tv_windows_box), empty, TRUE, TRUE, 0);
    }
  else
    {
      const guint per_row = 4;
      GtkWidget *row_box = NULL;

      for (guint i = 0; i < ws_wins->len; i++)
        {
          if (i % per_row == 0)
            {
              row_box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 18);
              gtk_widget_set_halign (row_box, GTK_ALIGN_CENTER);
              gtk_box_pack_start (GTK_BOX (tb->tv_windows_box), row_box, FALSE, FALSE, 0);
            }

          WnckWindow *win = WNCK_WINDOW (g_ptr_array_index (ws_wins, i));
          const gchar *title = wnck_window_get_name (win);
          const gchar *safe_title = (title != NULL && title[0] != '\0') ? title : "Window";

          GtkWidget *card = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
          GtkStyleContext *cctx = gtk_widget_get_style_context (card);
          gtk_style_context_add_class (cctx, "tv-win-card");
          if (win == active)
            gtk_style_context_add_class (cctx, "active");

          /* Header row: icon + title + X close */
          GtkWidget *hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
          gtk_style_context_add_class (gtk_widget_get_style_context (hdr), "tv-win-hdr");

          GtkWidget *title_btn = gtk_button_new ();
          gtk_button_set_relief (GTK_BUTTON (title_btn), GTK_RELIEF_NONE);
          gtk_style_context_add_class (gtk_widget_get_style_context (title_btn), "hover-thumb-title-btn");
          gtk_widget_set_hexpand (title_btn, TRUE);

          GtkWidget *tbox = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
          GdkPixbuf *mini = wnck_window_get_mini_icon (win);
          if (mini != NULL)
            {
              GdkPixbuf *sc = gdk_pixbuf_scale_simple (mini, 18, 18, GDK_INTERP_BILINEAR);
              if (sc != NULL)
                {
                  gtk_box_pack_start (GTK_BOX (tbox), gtk_image_new_from_pixbuf (sc), FALSE, FALSE, 0);
                  g_object_unref (sc);
                }
            }

          GtkWidget *lbl = gtk_label_new (safe_title);
          gtk_style_context_add_class (gtk_widget_get_style_context (lbl), "tv-win-title");
          gtk_label_set_ellipsize (GTK_LABEL (lbl), PANGO_ELLIPSIZE_END);
          gtk_label_set_max_width_chars (GTK_LABEL (lbl), 26);
          gtk_label_set_xalign (GTK_LABEL (lbl), 0.0f);
          gtk_box_pack_start (GTK_BOX (tbox), lbl, TRUE, TRUE, 0);
          gtk_container_add (GTK_CONTAINER (title_btn), tbox);

          g_object_set_data (G_OBJECT (title_btn), "taskbar", tb);
          g_signal_connect (title_btn, "clicked", G_CALLBACK (on_tv_window_clicked), win);
          g_signal_connect (title_btn, "button-press-event", G_CALLBACK (on_tv_card_button_press), win);

          GtkWidget *close_btn = gtk_button_new_with_label ("×");
          gtk_button_set_relief (GTK_BUTTON (close_btn), GTK_RELIEF_NONE);
          gtk_style_context_add_class (gtk_widget_get_style_context (close_btn), "hover-win-close");
          g_object_set_data (G_OBJECT (close_btn), "taskbar", tb);
          g_signal_connect (close_btn, "clicked", G_CALLBACK (on_tv_close_clicked), win);

          gtk_box_pack_start (GTK_BOX (hdr), title_btn, TRUE, TRUE, 0);
          gtk_box_pack_end (GTK_BOX (hdr), close_btn, FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (card), hdr, FALSE, FALSE, 0);

          /* Live thumbnail preview body */
          GtkWidget *thumb_btn = gtk_button_new ();
          gtk_button_set_relief (GTK_BUTTON (thumb_btn), GTK_RELIEF_NONE);
          gtk_style_context_add_class (gtk_widget_get_style_context (thumb_btn), "hover-thumb-btn");

          cairo_surface_t *thumb = get_or_update_window_thumbnail (tb, win, TV_THUMB_W, TV_THUMB_H);
          if (thumb != NULL)
            {
              gtk_container_add (GTK_CONTAINER (thumb_btn), gtk_image_new_from_surface (thumb));
              cairo_surface_destroy (thumb);
            }

          g_object_set_data (G_OBJECT (thumb_btn), "taskbar", tb);
          g_signal_connect (thumb_btn, "clicked", G_CALLBACK (on_tv_window_clicked), win);
          g_signal_connect (thumb_btn, "button-press-event", G_CALLBACK (on_tv_card_button_press), win);

          gtk_box_pack_start (GTK_BOX (card), thumb_btn, FALSE, FALSE, 0);
          gtk_box_pack_start (GTK_BOX (row_box), card, FALSE, FALSE, 0);
        }
    }

  g_ptr_array_free (ws_wins, TRUE);
  gtk_widget_show_all (tb->tv_windows_box);
}

static void
update_tv_ws_preview_highlight (Taskbar *tb)
{
  if (tb == NULL || tb->tv_ws_strip == NULL)
    return;
  GList *children = gtk_container_get_children (GTK_CONTAINER (tb->tv_ws_strip));
  for (GList *l = children; l != NULL; l = l->next)
    {
      GtkWidget *tile = GTK_WIDGET (l->data);
      gpointer tag = g_object_get_data (G_OBJECT (tile), "ws-index-tag");
      if (tag == NULL)
        continue;
      gint idx = GPOINTER_TO_INT (tag) - 1;
      GtkStyleContext *ctx = gtk_widget_get_style_context (tile);
      if (idx == tb->tv_selected_ws)
        gtk_style_context_add_class (ctx, "previewing");
      else
        gtk_style_context_remove_class (ctx, "previewing");
    }
  g_list_free (children);
}

static gboolean
on_tv_ws_enter (GtkWidget *widget, GdkEventCrossing *ev, gpointer user_data)
{
  if (ev->detail == GDK_NOTIFY_INFERIOR)
    return FALSE;
  Taskbar *tb = g_object_get_data (G_OBJECT (widget), "taskbar");
  gint idx = GPOINTER_TO_INT (user_data);
  if (tb != NULL && idx != tb->tv_selected_ws)
    {
      tb->tv_selected_ws = idx;
      update_tv_ws_preview_highlight (tb);
      populate_tv_windows (tb, idx);
    }
  return FALSE;
}

static void
on_tv_ws_clicked (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  gint idx = GPOINTER_TO_INT (user_data);
  if (tb != NULL)
    {
      WnckWorkspace *ws = wnck_screen_get_workspace (tb->screen, idx);
      if (ws != NULL)
        wnck_workspace_activate (ws, gtk_get_current_event_time ());
      hide_task_view (tb);
    }
}

static void
on_tv_ws_remove (GtkButton *btn, gpointer user_data)
{
  Taskbar *tb = g_object_get_data (G_OBJECT (btn), "taskbar");
  gint idx = GPOINTER_TO_INT (user_data);
  if (tb == NULL)
    return;

  gint count = wnck_screen_get_workspace_count (tb->screen);
  if (count <= 1 || idx < 0 || idx >= count)
    return;

  /* Shift windows cleanly so closing Desktop idx preserves all windows like Windows 11 */
  for (GList *l = wnck_screen_get_windows (tb->screen); l != NULL; l = l->next)
    {
      WnckWindow *win = WNCK_WINDOW (l->data);
      if (!should_show_window (win) || wnck_window_is_pinned (win))
        continue;
      WnckWorkspace *wws = wnck_window_get_workspace (win);
      if (wws == NULL)
        continue;
      gint wnum = wnck_workspace_get_number (wws);
      if (wnum == idx)
        {
          WnckWorkspace *dst = wnck_screen_get_workspace (tb->screen, idx > 0 ? idx - 1 : 0);
          if (dst != NULL && dst != wws)
            wnck_window_move_to_workspace (win, dst);
        }
      else if (wnum > idx)
        {
          WnckWorkspace *dst = wnck_screen_get_workspace (tb->screen, wnum - 1);
          if (dst != NULL)
            wnck_window_move_to_workspace (win, dst);
        }
    }

  WnckWorkspace *active_ws = wnck_screen_get_active_workspace (tb->screen);
  if (active_ws != NULL)
    {
      gint anum = wnck_workspace_get_number (active_ws);
      if (anum >= idx && anum > 0)
        {
          WnckWorkspace *dst = wnck_screen_get_workspace (tb->screen, anum - 1);
          if (dst != NULL)
            wnck_workspace_activate (dst, gtk_get_current_event_time ());
        }
    }

  gchar *cmd = g_strdup_printf ("xfconf-query -c xfwm4 -p /general/workspace_count -s %d", count - 1);
  g_spawn_command_line_async (cmd, NULL);
  g_free (cmd);

  gint next_sel = (idx >= count - 1) ? (count - 2) : idx;
  schedule_tv_rebuild (tb, MAX (0, next_sel), 240);
}

static void
on_tv_ws_add (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;
  if (tb == NULL)
    return;
  gint count = wnck_screen_get_workspace_count (tb->screen);
  if (count >= TV_MAX_WS)
    return;

  gchar *cmd = g_strdup_printf ("xfconf-query -c xfwm4 -p /general/workspace_count -s %d", count + 1);
  g_spawn_command_line_async (cmd, NULL);
  g_free (cmd);
  schedule_tv_rebuild (tb, count, 240);
}

static gboolean
on_tv_backdrop_press (GtkWidget *widget, GdkEventButton *ev, gpointer user_data)
{
  (void) widget;
  if (ev->button == GDK_BUTTON_PRIMARY)
    {
      hide_task_view ((Taskbar *) user_data);
      return TRUE;
    }
  return FALSE;
}

static gboolean
on_tv_consume_press (GtkWidget *widget, GdkEventButton *ev, gpointer user_data)
{
  (void) widget;
  (void) ev;
  (void) user_data;
  return TRUE;
}

static void
rebuild_task_view (Taskbar *tb, gint select_ws)
{
  if (tb == NULL || tb->task_view_win == NULL)
    return;

  GdkDisplay *display = gdk_display_get_default ();
  GdkMonitor *monitor = gdk_display_get_primary_monitor (display);
  if (monitor == NULL)
    monitor = gdk_display_get_monitor (display, 0);
  GdkRectangle geom = { 0, 0, 1920, 1080 };
  if (monitor != NULL)
    gdk_monitor_get_geometry (monitor, &geom);

  gint tv_w = geom.width;
  gint tv_h = MAX (300, geom.height - BAR_HEIGHT - BOTTOM_GAP);

  wnck_screen_force_update (tb->screen);

  /* Refresh live thumbnails for active workspace windows before drawing desktop previews */
  for (GList *l = wnck_screen_get_windows (tb->screen); l != NULL; l = l->next)
    {
      WnckWindow *win = WNCK_WINDOW (l->data);
      if (should_show_window (win) && !wnck_window_is_minimized (win))
        cache_window_thumbnail (tb, win);
    }

  gint ws_count = wnck_screen_get_workspace_count (tb->screen);
  WnckWorkspace *active_ws = wnck_screen_get_active_workspace (tb->screen);
  gint active_num = active_ws ? wnck_workspace_get_number (active_ws) : 0;

  if (select_ws < 0 || select_ws >= ws_count)
    tb->tv_selected_ws = active_num;
  else
    tb->tv_selected_ws = select_ws;

  GtkWidget *old_child = gtk_bin_get_child (GTK_BIN (tb->task_view_win));
  if (old_child != NULL)
    gtk_widget_destroy (old_child);

  GtkWidget *backdrop = gtk_event_box_new ();
  gtk_event_box_set_visible_window (GTK_EVENT_BOX (backdrop), TRUE);
  gtk_style_context_add_class (gtk_widget_get_style_context (backdrop), "tv-backdrop");
  g_signal_connect (backdrop, "button-press-event", G_CALLBACK (on_tv_backdrop_press), tb);

  GtkWidget *root_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  gtk_container_add (GTK_CONTAINER (backdrop), root_box);

  /* Upper/center scrollable window preview grid */
  GtkWidget *scroll = gtk_scrolled_window_new (NULL, NULL);
  gtk_style_context_add_class (gtk_widget_get_style_context (scroll), "tv-scroll");
  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_widget_set_hexpand (scroll, TRUE);
  gtk_widget_set_vexpand (scroll, TRUE);

  tb->tv_windows_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 18);
  gtk_style_context_add_class (gtk_widget_get_style_context (tb->tv_windows_box), "tv-windows-area");
  gtk_widget_set_halign (tb->tv_windows_box, GTK_ALIGN_CENTER);
  gtk_widget_set_valign (tb->tv_windows_box, GTK_ALIGN_CENTER);
  gtk_container_add (GTK_CONTAINER (scroll), tb->tv_windows_box);
  gtk_box_pack_start (GTK_BOX (root_box), scroll, TRUE, TRUE, 0);

  /* Bottom Virtual Desktops dock */
  GtkWidget *dock_wrap = gtk_event_box_new ();
  gtk_event_box_set_visible_window (GTK_EVENT_BOX (dock_wrap), FALSE);
  gtk_widget_set_halign (dock_wrap, GTK_ALIGN_CENTER);
  g_signal_connect (dock_wrap, "button-press-event", G_CALLBACK (on_tv_consume_press), tb);

  GtkWidget *dock = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_style_context_add_class (gtk_widget_get_style_context (dock), "tv-ws-dock");
  gtk_container_add (GTK_CONTAINER (dock_wrap), dock);

  tb->tv_ws_strip = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 14);
  gtk_box_pack_start (GTK_BOX (dock), tb->tv_ws_strip, FALSE, FALSE, 0);

  for (GList *l = wnck_screen_get_workspaces (tb->screen); l != NULL; l = l->next)
    {
      WnckWorkspace *ws = WNCK_WORKSPACE (l->data);
      gint idx = wnck_workspace_get_number (ws);

      GtkWidget *tile_ev = gtk_event_box_new ();
      gtk_event_box_set_visible_window (GTK_EVENT_BOX (tile_ev), FALSE);
      gtk_widget_add_events (tile_ev, GDK_ENTER_NOTIFY_MASK);
      g_object_set_data (G_OBJECT (tile_ev), "taskbar", tb);
      g_object_set_data (G_OBJECT (tile_ev), "ws-index-tag", GINT_TO_POINTER (idx + 1));
      g_signal_connect (tile_ev, "enter-notify-event", G_CALLBACK (on_tv_ws_enter), GINT_TO_POINTER (idx));

      GtkStyleContext *tctx = gtk_widget_get_style_context (tile_ev);
      gtk_style_context_add_class (tctx, "tv-ws-tile");
      if (idx == active_num)
        gtk_style_context_add_class (tctx, "active");
      if (idx == tb->tv_selected_ws)
        gtk_style_context_add_class (tctx, "previewing");

      GtkWidget *tile = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
      gtk_container_add (GTK_CONTAINER (tile_ev), tile);

      GtkWidget *thdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
      gchar *lbl_txt = g_strdup_printf ("Desktop %d", idx + 1);
      GtkWidget *lbl = gtk_label_new (lbl_txt);
      g_free (lbl_txt);
      gtk_style_context_add_class (gtk_widget_get_style_context (lbl), "tv-ws-label");
      gtk_label_set_xalign (GTK_LABEL (lbl), 0.0f);
      gtk_box_pack_start (GTK_BOX (thdr), lbl, TRUE, TRUE, 2);

      if (ws_count > 1)
        {
          GtkWidget *rm_btn = gtk_button_new_with_label ("×");
          gtk_button_set_relief (GTK_BUTTON (rm_btn), GTK_RELIEF_NONE);
          gtk_style_context_add_class (gtk_widget_get_style_context (rm_btn), "tv-ws-close");
          g_object_set_data (G_OBJECT (rm_btn), "taskbar", tb);
          g_signal_connect (rm_btn, "clicked", G_CALLBACK (on_tv_ws_remove), GINT_TO_POINTER (idx));
          gtk_box_pack_end (GTK_BOX (thdr), rm_btn, FALSE, FALSE, 0);
        }
      gtk_box_pack_start (GTK_BOX (tile), thdr, FALSE, FALSE, 0);

      GtkWidget *thumb_btn = gtk_button_new ();
      gtk_button_set_relief (GTK_BUTTON (thumb_btn), GTK_RELIEF_NONE);
      gtk_style_context_add_class (gtk_widget_get_style_context (thumb_btn), "tv-ws-thumb-btn");
      cairo_surface_t *ws_surf = build_workspace_preview_surface (tb, ws, &geom);
      if (ws_surf != NULL)
        {
          gtk_container_add (GTK_CONTAINER (thumb_btn), gtk_image_new_from_surface (ws_surf));
          cairo_surface_destroy (ws_surf);
        }
      g_object_set_data (G_OBJECT (thumb_btn), "taskbar", tb);
      g_signal_connect (thumb_btn, "clicked", G_CALLBACK (on_tv_ws_clicked), GINT_TO_POINTER (idx));
      gtk_box_pack_start (GTK_BOX (tile), thumb_btn, FALSE, FALSE, 0);

      gtk_box_pack_start (GTK_BOX (tb->tv_ws_strip), tile_ev, FALSE, FALSE, 0);
    }

  /* "New desktop" card (+) on the right */
  if (ws_count < TV_MAX_WS)
    {
      GtkWidget *add_tile = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
      gtk_style_context_add_class (gtk_widget_get_style_context (add_tile), "tv-ws-tile");

      GtkWidget *add_hdr = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
      GtkWidget *add_lbl = gtk_label_new ("New desktop");
      gtk_style_context_add_class (gtk_widget_get_style_context (add_lbl), "tv-ws-label");
      gtk_label_set_xalign (GTK_LABEL (add_lbl), 0.0f);
      gtk_box_pack_start (GTK_BOX (add_hdr), add_lbl, TRUE, TRUE, 2);
      gtk_box_pack_start (GTK_BOX (add_tile), add_hdr, FALSE, FALSE, 0);

      GtkWidget *add_btn = gtk_button_new_with_label ("+");
      gtk_button_set_relief (GTK_BUTTON (add_btn), GTK_RELIEF_NONE);
      gtk_style_context_add_class (gtk_widget_get_style_context (add_btn), "tv-ws-add-btn");
      g_signal_connect (add_btn, "clicked", G_CALLBACK (on_tv_ws_add), tb);
      gtk_box_pack_start (GTK_BOX (add_tile), add_btn, FALSE, FALSE, 0);

      gtk_box_pack_start (GTK_BOX (tb->tv_ws_strip), add_tile, FALSE, FALSE, 0);
    }

  gtk_box_pack_end (GTK_BOX (root_box), dock_wrap, FALSE, FALSE, 16);

  gtk_container_add (GTK_CONTAINER (tb->task_view_win), backdrop);
  populate_tv_windows (tb, tb->tv_selected_ws);

  gtk_window_resize (GTK_WINDOW (tb->task_view_win), tv_w, tv_h);
  gtk_window_move (GTK_WINDOW (tb->task_view_win), geom.x, geom.y);
  gtk_widget_show_all (tb->task_view_win);
  gtk_window_present (GTK_WINDOW (tb->task_view_win));
}

static void
on_task_view_clicked (GtkButton *btn, gpointer user_data)
{
  (void) btn;
  Taskbar *tb = user_data;

  hide_stale_tooltips (tb);
  hide_hover_preview (tb);

  if (tb->start_menu != NULL)
    gtk_widget_hide (tb->start_menu);
  if (tb->notif_win != NULL)
    gtk_widget_hide (tb->notif_win);
  if (tb->kbd_win != NULL)
    gtk_widget_hide (tb->kbd_win);

  if (tb->task_view_win != NULL && gtk_widget_get_visible (tb->task_view_win))
    {
      hide_task_view (tb);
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

  rebuild_task_view (tb, -1);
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
  gchar *path = g_build_filename (g_get_home_dir (), ".local/share/win11-taskbar/style.css", NULL);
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
  tb->app_groups = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, app_group_free);
  tb->win_to_group = g_hash_table_new (g_direct_hash, g_direct_equal);
  tb->thumb_cache = g_hash_table_new_full (g_direct_hash, g_direct_equal, NULL, destroy_cairo_surface);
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
  /* Standard EWMH dock without _NET_WM_STATE_ABOVE so fullscreen apps cover it */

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
  g_signal_connect (tb->screen, "active-window-changed", G_CALLBACK (on_active_window_dismiss_tooltips), tb);

  gtk_widget_add_events (tb->window, GDK_LEAVE_NOTIFY_MASK | GDK_BUTTON_PRESS_MASK | GDK_FOCUS_CHANGE_MASK);
  g_signal_connect (tb->window, "leave-notify-event", G_CALLBACK (on_bar_dismiss_tooltips), tb);
  g_signal_connect (tb->window, "focus-out-event", G_CALLBACK (on_bar_dismiss_tooltips), tb);
  g_signal_connect (tb->window, "button-press-event", G_CALLBACK (on_bar_dismiss_tooltips), tb);
  g_signal_connect (tb->apps_box, "add", G_CALLBACK (on_apps_box_child_added), tb);
  attach_tooltip_guard_recursive (tb->bar, tb);

  gtk_widget_show_all (tb->window);
  sync_pinned_visibility (tb);
  g_unix_signal_add (SIGUSR1, on_sigusr1_toggle_start, tb);
  gtk_main ();
  return 0;
}
