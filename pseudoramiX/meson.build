libxserver_pseudoramix = static_library('libxserver_pseudoramiX',
    'pseudoramiX.c',
    include_directories: inc,
    dependencies: common_dep,
)

if get_option('tests')
    pseudoramix_test = executable('pseudoramix-test',
        'test/pseudoramix-test.c',
        include_directories: inc,
        dependencies: common_dep,
    )
    test('pseudoramix', pseudoramix_test, suite: 'pseudoramiX')
endif
