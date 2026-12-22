project('win11-taskbar', 'c',
  version: '0.4.0',
  default_options: ['c_std=gnu11', 'warning_level=2'])

gtk3 = dependency('gtk+-3.0')
gio  = dependency('gio-2.0')
wnck = dependency('libwnck-3.0')
x11        = dependency('x11')
xcomp      = dependency('xcomposite')
cairo_xlib = dependency('cairo-xlib')

executable('win11-taskbar',
  'src/main.c',
  dependencies: [gtk3, gio, wnck, x11, xcomp, cairo_xlib],
  c_args: ['-DWNCK_I_KNOW_THIS_IS_UNSTABLE'],
  install: true)
