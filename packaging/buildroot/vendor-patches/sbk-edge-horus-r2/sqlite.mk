# Exactly the amalgamation pinned by the application's dependency lock.
SQLITE_VERSION = 3.54.1
SQLITE_SOURCE = sqlite-amalgamation-3540100.zip
SQLITE_SITE = https://sqlite.org/2026
SQLITE_LICENSE = Public domain
SQLITE_LICENSE_FILES = sqlite3.h
SQLITE_INSTALL_STAGING = YES
define SQLITE_EXTRACT_CMDS
	for file in sqlite3.c sqlite3.h sqlite3ext.h; do \
		unzip -p $(SQLITE_DL_DIR)/$(SQLITE_SOURCE) \
			sqlite-amalgamation-3540100/$$file > $(@D)/$$file || exit 1; \
	done
endef
define SQLITE_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -fPIC -DSQLITE_THREADSAFE=1 \
		-DSQLITE_ENABLE_COLUMN_METADATA -DSQLITE_SECURE_DELETE \
		-shared -Wl,-soname,libsqlite3.so.0 -o $(@D)/libsqlite3.so.0 \
		$(@D)/sqlite3.c $(TARGET_LDFLAGS) -lpthread -ldl -lm
endef
define SQLITE_INSTALL_STAGING_CMDS
	$(INSTALL) -D -m 0755 $(@D)/libsqlite3.so.0 $(STAGING_DIR)/usr/lib/libsqlite3.so.0
	ln -sf libsqlite3.so.0 $(STAGING_DIR)/usr/lib/libsqlite3.so
	$(INSTALL) -D -m 0644 $(@D)/sqlite3.h $(STAGING_DIR)/usr/include/sqlite3.h
	$(INSTALL) -D -m 0644 $(@D)/sqlite3ext.h $(STAGING_DIR)/usr/include/sqlite3ext.h
	printf 'prefix=/usr\nlibdir=/usr/lib\nincludedir=/usr/include\n\nName: SQLite\nDescription: SQLite database library\nVersion: $(SQLITE_VERSION)\nLibs: -L/usr/lib -lsqlite3\nLibs.private: -lpthread -ldl -lm\nCflags: -I/usr/include\n' > $(STAGING_DIR)/usr/lib/pkgconfig/sqlite3.pc
endef
define SQLITE_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/libsqlite3.so.0 $(TARGET_DIR)/usr/lib/libsqlite3.so.0
	ln -sf libsqlite3.so.0 $(TARGET_DIR)/usr/lib/libsqlite3.so
endef
$(eval $(generic-package))
