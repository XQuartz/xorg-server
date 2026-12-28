iosurface = dependency('IOSurface', method: 'extraframework')
quartzcore = dependency('QuartzCore', method: 'extraframework')

libXquartzCdp = static_library('XquartzCdp',
    [
     'cdpAppleWM.m',
     'cdpCursor.m',
     'cdpFrame.m',
     'cdpFullscreen.m',
     'cdpPixmap.m',
     'cdpScreen.m',
     'cdpWM.m',
     'cdpWmArbitrator.m',
    ],
    include_directories: [inc, '..', '../../../pseudoramiX', top_dir_inc],
    c_args: [bundle_id_def, '-DXQUARTZ'],
    objc_args: [bundle_id_def, '-DXQUARTZ', '-fobjc-arc'],
    dependencies: [xproto_dep, pixman_dep, cocoa, iosurface, quartzcore],
    link_with: [libxserver_pseudoramix],
)

if get_option('tests')
    cdp_test_deps = [xproto_dep, pixman_dep, cocoa, iosurface, quartzcore]
    cdp_test_sources = ['test/cdp-test-stubs.m', '../quartzProperty.c']
    cdp_test_libs = [
        libXquartzCdp,
        libxserver_pseudoramix,
        libxserver_fb,
        libxserver,
        libxserver_xkb_stubs,
    ]

    cdp_screen_test = executable('cdp-screen-test',
        ['test/cdp-screen-test.m'] + cdp_test_sources,
        include_directories: [inc, '..', '../../../pseudoramiX', top_dir_inc],
        c_args: [bundle_id_def, '-DXQUARTZ'],
        objc_args: [bundle_id_def, '-DXQUARTZ', '-fobjc-arc'],
        dependencies: cdp_test_deps,
        link_with: cdp_test_libs,
    )
    test('cdp-screen', cdp_screen_test, suite: 'xquartz')

    cdp_pixmap_test = executable('cdp-pixmap-test',
        ['test/cdp-pixmap-test.m'] + cdp_test_sources,
        include_directories: [inc, '..', '../../../pseudoramiX', top_dir_inc],
        c_args: [bundle_id_def, '-DXQUARTZ'],
        objc_args: [bundle_id_def, '-DXQUARTZ', '-fobjc-arc'],
        dependencies: cdp_test_deps,
        link_with: cdp_test_libs,
    )
    test('cdp-pixmap', cdp_pixmap_test, suite: 'xquartz')

    cdp_frame_test = executable('cdp-frame-test',
        ['test/cdp-frame-test.m'] + cdp_test_sources,
        include_directories: [inc, '..', '../../../pseudoramiX', top_dir_inc],
        c_args: [bundle_id_def, '-DXQUARTZ'],
        objc_args: [bundle_id_def, '-DXQUARTZ', '-fobjc-arc'],
        dependencies: cdp_test_deps,
        link_with: cdp_test_libs,
    )
    test('cdp-frame', cdp_frame_test, suite: 'xquartz')

    cdp_cursor_test = executable('cdp-cursor-test',
        ['test/cdp-cursor-test.m'] + cdp_test_sources,
        include_directories: [inc, '..', '../../../pseudoramiX', top_dir_inc],
        c_args: [bundle_id_def, '-DXQUARTZ'],
        objc_args: [bundle_id_def, '-DXQUARTZ', '-fobjc-arc'],
        dependencies: cdp_test_deps,
        link_with: cdp_test_libs,
    )
    test('cdp-cursor', cdp_cursor_test, suite: 'xquartz')

    cdp_applewm_test = executable('cdp-applewm-test',
        ['test/cdp-applewm-test.m'] + cdp_test_sources,
        include_directories: [inc, '..', '../../../pseudoramiX', top_dir_inc],
        c_args: [bundle_id_def, '-DXQUARTZ'],
        objc_args: [bundle_id_def, '-DXQUARTZ', '-fobjc-arc'],
        dependencies: cdp_test_deps,
        link_with: cdp_test_libs,
    )
    test('cdp-applewm', cdp_applewm_test, suite: 'xquartz')

    cdp_wm_test = executable('cdp-wm-test',
        ['test/cdp-wm-test.m'] + cdp_test_sources,
        include_directories: [inc, '..', '../../../pseudoramiX', top_dir_inc],
        c_args: [bundle_id_def, '-DXQUARTZ'],
        objc_args: [bundle_id_def, '-DXQUARTZ', '-fobjc-arc'],
        dependencies: cdp_test_deps,
        link_with: cdp_test_libs,
    )
    test('cdp-wm', cdp_wm_test, suite: 'xquartz')

    cdp_fullscreen_test = executable('cdp-fullscreen-test',
        ['test/cdp-fullscreen-test.m'] + cdp_test_sources,
        include_directories: [inc, '..', '../../../pseudoramiX', top_dir_inc],
        c_args: [bundle_id_def, '-DXQUARTZ'],
        objc_args: [bundle_id_def, '-DXQUARTZ', '-fobjc-arc'],
        dependencies: cdp_test_deps,
        link_with: cdp_test_libs,
    )
    test('cdp-fullscreen', cdp_fullscreen_test, suite: 'xquartz')
endif
