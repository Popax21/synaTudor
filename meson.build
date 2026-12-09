project('synaTudor', ['c'],
    version: '1.0.0',
    meson_version: '>= 0.57.0'
)

INSTALL_DIR = '/sbin/tudor'

subdir('libtudor')
subdir('cli')

if get_option('fprintd')
    subdir('tudor-host')
    subdir('tudor-host-launcher')
    subdir('libfprint-tod')
endif
