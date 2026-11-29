# Qt host tools and Windows libraries must use the same source version.
package=qt
$(package)_version=6.12.0
$(package)_download_path=https://download.qt.io/official_releases/qt/6.12/$($(package)_version)/submodules
$(package)_file_name=qtbase-everywhere-src-$($(package)_version).tar.xz
$(package)_sha256_hash=a951bd163c7b80fc6b8c88d7668fb56abf91c152373e13c10666763238131307
$(package)_dependencies=native_cmake
$(package)_mingw32_dependencies=native_qt native_qttools
$(package)_linux_dependencies=openssl xkbcommon $(linux_qt_host_tools)

$(package)_config_opts_mingw32 = \
    -DCMAKE_SYSTEM_NAME=Windows \
    -DFEATURE_schannel=ON \
    -DFEATURE_openssl=OFF \
    -DCMAKE_RC_COMPILER="$(host)-windres" \
    -DQT_HOST_PATH=$(build_prefix) \
    -DCMAKE_FIND_ROOT_PATH=$(host_prefix) \
    -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY \
    -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY \
    -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY \
    -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER

# Qt uses target pkg-config paths to find the XCB extension headers.
$(package)_config_opts_linux = $(linux_qt_cmake_cross) \
    -DFEATURE_xcb=ON \
    -DFEATURE_glib=OFF \
    -DFEATURE_gssapi=OFF \
    -DFEATURE_vulkan=OFF \
    -DFEATURE_xcb_sm=OFF \
    -DINPUT_openssl=linked \
    -DOPENSSL_ROOT_DIR="$(host_prefix)" \
    -DOPENSSL_USE_STATIC_LIBS=ON

define $(package)_config_cmds
  $(if $(filter linux,$(host_os)),$(linux_qt_pkg_env)) \
  $(build_prefix)/bin/cmake -S . -B build -G "Unix Makefiles" \
    -DCMAKE_INSTALL_PREFIX=$(host_prefix) \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER="$(firstword $(host_CC))" \
    -DCMAKE_C_COMPILER_ARG1="$(wordlist 2,99,$(host_CC))" \
    -DCMAKE_CXX_COMPILER="$(firstword $(host_CXX))" \
    -DCMAKE_CXX_COMPILER_ARG1="$(wordlist 2,99,$(host_CXX))" \
    -DBUILD_SHARED_LIBS=OFF \
    -DQT_BUILD_TESTS=OFF \
    -DQT_BUILD_EXAMPLES=OFF \
    -DCMAKE_INSTALL_LIBDIR=lib \
    $($(package)_config_opts) \
    -DFEATURE_system_zlib=OFF \
    -DFEATURE_system_pcre2=OFF \
    -DFEATURE_system_doubleconversion=OFF \
    -DFEATURE_system_libb2=OFF \
    -DFEATURE_icu=OFF \
    -DFEATURE_zstd=OFF \
    -DFEATURE_dbus=OFF \
    -DFEATURE_sql=OFF \
    -DFEATURE_opengl=OFF \
    -DINPUT_opengl=no \
    -DFEATURE_system_freetype=OFF \
    -DFEATURE_system_harfbuzz=OFF \
    -DFEATURE_system_png=OFF \
    -DFEATURE_system_jpeg=OFF \
    -DFEATURE_printsupport=OFF
endef

define $(package)_build_cmds
  $(MAKE) -C build
endef

define $(package)_stage_cmds
  DESTDIR=$($(package)_staging_dir) $(build_prefix)/bin/cmake --install build && \
  mkdir -p $($(package)_staging_prefix_dir)/share/licenses/qtbase && \
  cp -R LICENSES/. $($(package)_staging_prefix_dir)/share/licenses/qtbase/
endef
