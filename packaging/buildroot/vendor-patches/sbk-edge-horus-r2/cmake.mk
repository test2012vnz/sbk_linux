# Host-only SDK tool, compatible with SBK's CMake >= 3.25 requirement.
CMAKE_VERSION_MAJOR = 3.31
CMAKE_VERSION = 3.31.8
CMAKE_SITE = https://github.com/Kitware/CMake/releases/download/v$(CMAKE_VERSION)
CMAKE_LICENSE = BSD-3-Clause
CMAKE_LICENSE_FILES = Copyright.txt
HOST_CMAKE_DEPENDENCIES = host-libopenssl
define HOST_CMAKE_CONFIGURE_CMDS
	cd $(@D) && $(HOST_CONFIGURE_OPTS) \
		CC="$(HOSTCC_NOCCACHE)" CXX="$(HOSTCXX_NOCCACHE)" \
		./bootstrap --prefix=$(HOST_DIR) --parallel=$(PARALLEL_JOBS) -- \
		-DCMAKE_BUILD_TYPE=Release -DCMAKE_USE_OPENSSL=ON \
		-DOPENSSL_ROOT_DIR=$(HOST_DIR) -DBUILD_CursesDialog=OFF \
		-DCMAKE_C_FLAGS="$(filter-out -I%,$(HOST_CFLAGS))" \
		-DCMAKE_CXX_FLAGS="$(filter-out -I%,$(HOST_CXXFLAGS))" \
		-DCMAKE_EXE_LINKER_FLAGS="$(HOST_LDFLAGS)"
endef
define HOST_CMAKE_BUILD_CMDS
	$(HOST_MAKE_ENV) $(MAKE) -C $(@D)
endef
define HOST_CMAKE_INSTALL_CMDS
	$(HOST_MAKE_ENV) $(MAKE) -C $(@D) install
endef
$(eval $(host-generic-package))
