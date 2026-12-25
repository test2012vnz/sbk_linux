STRONGSWAN_VERSION = 6.1.0
STRONGSWAN_SOURCE = strongswan-$(STRONGSWAN_VERSION).tar.bz2
STRONGSWAN_SITE = https://download.strongswan.org
STRONGSWAN_LICENSE = GPL-2.0+
STRONGSWAN_LICENSE_FILES = COPYING LICENSE
STRONGSWAN_INSTALL_STAGING = YES
STRONGSWAN_AUTORECONF = YES
STRONGSWAN_DEPENDENCIES = host-pkgconf openssl
STRONGSWAN_CONF_OPTS = --disable-defaults \
	--with-sysroot=$(STAGING_DIR) \
	--without-lib-prefix --with-ipseclibdir=/usr/lib \
	--with-plugindir=/usr/lib/ipsec/plugins --with-imcvdir=/usr/lib/ipsec/imcvs \
	--with-dev-headers=/usr/include \
	--enable-charon --enable-ikev2 --enable-swanctl --enable-vici \
	--enable-kernel-netlink --enable-socket-default \
	--enable-openssl --enable-pem --enable-x509 --enable-pubkey \
	--enable-pkcs1 --enable-pkcs8 --enable-pkcs12 --enable-constraints \
	--enable-revocation --enable-random --enable-nonce --enable-hmac \
	--enable-kdf --enable-resolve
define STRONGSWAN_VERIFY_IKEV2
	grep -Eq '^\# *define +USE_IKEV2([[:space:]]|$$)' $(@D)/config.h
endef
STRONGSWAN_POST_CONFIGURE_HOOKS += STRONGSWAN_VERIFY_IKEV2
$(eval $(autotools-package))
