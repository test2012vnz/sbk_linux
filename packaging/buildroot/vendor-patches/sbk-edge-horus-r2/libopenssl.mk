# SBK replacement for the hash-guarded R2 libopenssl recipe, AArch64/glibc.
LIBOPENSSL_VERSION = 3.5.10
LIBOPENSSL_SITE = https://github.com/openssl/openssl/releases/download/openssl-$(LIBOPENSSL_VERSION)
LIBOPENSSL_SOURCE = openssl-$(LIBOPENSSL_VERSION).tar.gz
LIBOPENSSL_LICENSE = Apache-2.0
LIBOPENSSL_LICENSE_FILES = LICENSE.txt
LIBOPENSSL_INSTALL_STAGING = YES
LIBOPENSSL_PROVIDES = openssl
LIBOPENSSL_DEPENDENCIES = zlib
HOST_LIBOPENSSL_DEPENDENCIES = host-zlib
define LIBOPENSSL_CONFIGURE_CMDS
	cd $(@D) && $(TARGET_CONFIGURE_OPTS) ./Configure linux-aarch64 \
		--prefix=/usr --libdir=lib --openssldir=/etc/ssl shared \
		no-tests no-docs no-legacy no-comp no-ssl3 no-tls1 no-tls1_1 \
		no-weak-ssl-ciphers
endef
define HOST_LIBOPENSSL_CONFIGURE_CMDS
	cd $(@D) && $(HOST_CONFIGURE_OPTS) ./Configure linux-x86_64 \
		--prefix=$(HOST_DIR) --libdir=lib --openssldir=$(HOST_DIR)/etc/ssl \
		shared no-tests no-docs
endef
define LIBOPENSSL_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D)
endef
define HOST_LIBOPENSSL_BUILD_CMDS
	$(HOST_MAKE_ENV) $(MAKE) -C $(@D)
endef
define LIBOPENSSL_INSTALL_STAGING_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) DESTDIR=$(STAGING_DIR) install_sw
endef
define LIBOPENSSL_INSTALL_TARGET_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) DESTDIR=$(TARGET_DIR) install_sw
	$(RM) -f $(TARGET_DIR)/usr/bin/c_rehash
endef
define HOST_LIBOPENSSL_INSTALL_CMDS
	$(HOST_MAKE_ENV) $(MAKE) -C $(@D) install_sw
endef
$(eval $(generic-package))
$(eval $(host-generic-package))
