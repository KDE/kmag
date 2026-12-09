if(QAccessibilityClient6_FOUND)
    set(HAVE_QACCESSIBILITYCLIENT TRUE)
else()
    set(HAVE_QACCESSIBILITYCLIENT FALSE)
endif()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/focustrackconfig.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/focustrackconfig.h"
)

ecm_setup_version(${RELEASE_SERVICE_VERSION}
    VARIABLE_PREFIX KMAG
    VERSION_HEADER kmag_version.h
)

add_executable(kmag)

target_sources(kmag PRIVATE
    kmagzoomview.cpp kmagzoomview.h
    kmagselrect.cpp kmagselrect.h
    kmag.cpp kmag.h
    colorsim.cpp colorsim.h
    kwinintegration.cpp kwinintegration.h
    main.cpp

    kmag.qrc
)

target_link_libraries(kmag
    KF6::KIOCore
    KF6::I18n
    KF6::XmlGui
    KF6::Crash
    Qt6::Core
    Qt6::Widgets
    Qt6::PrintSupport
    Qt6::DBus
)

if(QAccessibilityClient6_FOUND)
    target_link_libraries(kmag QAccessibilityClient6)
endif()

install(TARGETS kmag ${KDE_INSTALL_TARGETS_DEFAULT_ARGS})

# On Wayland KWin only grants access to its ScreenShot2 interface to applications
# whose desktop file lists it and whose Exec= line resolves to the calling executable,
# so use the absolute install path here.
file(READ org.kde.kmag.desktop KMAG_DESKTOP_FILE)
string(REGEX REPLACE "\nExec=kmag\n" "\nExec=${KDE_INSTALL_FULL_BINDIR}/kmag\n" KMAG_DESKTOP_FILE "${KMAG_DESKTOP_FILE}")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/org.kde.kmag.desktop "${KMAG_DESKTOP_FILE}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS org.kde.kmag.desktop)
install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/org.kde.kmag.desktop  DESTINATION  ${KDE_INSTALL_APPDIR})
install(FILES org.kde.kmag.metainfo.xml DESTINATION ${KDE_INSTALL_METAINFODIR})
