xplugin_dep = cc.find_library('Xplugin')

libXquartzXpr = static_library('XquartzXpr',
    [
     'appledri.c',
     'dri.c',
     'driWrap.c',
     'xprAccessibility.m',
     'xprAppleWM.c',
     'xprCursor.c',
     'xprDrag.m',
     'xprEvent.c',
     'xprFrame.c',
     'xprScreen.c',
    ],
    include_directories: [inc, '..', '../../../pseudoramiX', '../../../miext/rootless'],
    c_args: [bundle_id_def, '-DXQUARTZ'],
    objc_args: [bundle_id_def, '-DXQUARTZ', '-fobjc-arc'],
    dependencies: [xproto_dep, pixman_dep, xplugin_dep],
    link_with: libxserver_miext_rootless,
)
