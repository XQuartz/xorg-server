build_standalone_pbproxy = get_option('xpbproxy')

pbproxy_defs = [
    '-DXQUARTZ_DATA_DIR="@0@"'.format(xquartz_data_dir),
    bundle_id_def
]
if build_standalone_pbproxy
    pbproxy_defs += ['-DSTANDALONE_XPBPROXY']
endif

libapplewm_dep = dependency('applewm', version: '>=1.4')

# XSetIOErrorExitHandler is new in libX11 1.7.
xpbproxy_x11_dep = dependency('x11', version: '>=1.7.0')

cocoa = dependency('Cocoa', method: 'extraframework')
coreservices = dependency('CoreServices', method: 'extraframework')

# libxpbproxy_core omits NSUserDefaults+XQuartzDefaults.m so unit tests can link it standalone.
libxpbproxy_core = static_library('xpbproxy_core',
    ['main.m',
     'xpb-types.m',
     'xpb-x11.m',
     'xpb-requestor.m',
     'xpb-owner.m',
     'xpb-pasteboard.m',
     'xpb-sync.m',
     'xpb-dnd.m'],
    include_directories: ['..'],
    dependencies: [applewmproto_dep, libapplewm_dep, cocoa, coreservices, dependency('xfixes'),
                   dependency('xext'), xpbproxy_x11_dep],
    objc_args: pbproxy_defs + ['-fobjc-arc'],
)

libxpbproxy = static_library('xpbproxy',
    ['../NSUserDefaults+XQuartzDefaults.m'],
    include_directories: ['..'],
    link_whole: libxpbproxy_core,
    # link_whole merges the objects but not their dependencies.
    dependencies: [applewmproto_dep, libapplewm_dep, cocoa, coreservices, dependency('xfixes'),
                   dependency('xext'), xpbproxy_x11_dep],
    objc_args: pbproxy_defs + ['-fobjc-arc'],
)

xpb_types_test = executable('xpb-types-test',
    'test/xpb-types-test.m',
    include_directories: ['.'],
    link_with: libxpbproxy_core,
    dependencies: [cocoa, coreservices],
    objc_args: ['-fobjc-arc'],
)
test('xpb-types', xpb_types_test, suite: 'xquartz')

# standalone xpbproxy
if build_standalone_pbproxy
    xpbproxy = executable('xpbproxy',
        'app-main.m',
        link_with: libxpbproxy,
        dependencies: [cocoa, dependency('x11')],
        objc_args: pbproxy_defs + ['-fobjc-arc'],
        link_args: ['-Wl,-ObjC'],
        install: true,
    )

    # Drives a standalone xpbproxy on Xvfb as X11 clients and as a Mac app.
    xpbproxy_test = executable('xpbproxy-test',
        'test/xpbproxy-test.m',
        dependencies: [cocoa, dependency('x11'), dependency('xext')],
        objc_args: ['-fobjc-arc'],
    )
    test('xpbproxy-sync',
        find_program('test/run-xpbproxy-test.sh'),
        args: [xpbproxy, xpbproxy_test],
        is_parallel: false,
        timeout: 300,
        suite: 'xquartz',
    )
endif
