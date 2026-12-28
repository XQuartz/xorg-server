# Machine-independent rootless Composite compositor helper (miext/rootcomp).
# Sits above DIX, Composite, and miext/damage and below host-composited DDXs
# (such as hw/xwayland and future hw/xquartz/cdp or hw/xwin) to isolate DDX
# backends from X11 Composite redirection, backing-pixmap tracking, and damage
# batching without DDX-specific #ifdefs.

srcs_miext_rootcomp = [
    'rootcomp.c',
    'rootcomp_screen.c',
]

libxserver_miext_rootcomp = static_library('libxserver_miext_rootcomp',
    srcs_miext_rootcomp,
    include_directories: inc,
    dependencies: common_dep,
)
