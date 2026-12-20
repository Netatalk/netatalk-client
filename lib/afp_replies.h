/*!
 * @file
 * @brief The request builders and reply parsers of AFP commands
 *
 * Part of the protocol layer, with the call that picks a reply's parser.
 * Lanes: data, metadata, directory, session.
 * Southbound: the DSI layer, which hands a reply up through that call.
 */

#ifndef __AFP_REPLIES_H_
#define __AFP_REPLIES_H_

/* The longest request a builder writes: FPMoveAndRename's DSI header and
 * parameters, 28 bytes, and three UTF-8 paths of a 7-byte header and a name */
#define AFP_FRAME_MAX (28U + 3U * (7U + AFPC_MAX_NAME_BYTES - 1U))

int afp_getfiledirparms_request(struct afp_volume *volume, unsigned int did,
                                unsigned int filebitmap,
                                unsigned int dirbitmap, const char *pathname,
                                char *frame, size_t size);
int afp_enumerateext2_request(struct afp_volume *volume, unsigned int dirid,
                              unsigned int filebitmap, unsigned int dirbitmap,
                              unsigned short reqcount,
                              unsigned long startindex, const char *pathname,
                              char *frame, size_t size);
int afp_readext_request(struct afp_server *server, unsigned short forkid,
                        uint64_t offset, uint64_t count, char *frame);
int afp_writeext_request(struct afp_server *server, unsigned short forkid,
                         unsigned char flag, uint64_t offset,
                         uint64_t reqcount, char *frame);
int afp_fork_request(struct afp_server *server, unsigned char command,
                     unsigned short forkid, char *frame);
int afp_createfile_request(struct afp_volume *volume, unsigned char flag,
                           unsigned int did, const char *pathname,
                           char *frame, size_t size);
int afp_openfork_request(struct afp_volume *volume, unsigned char forktype,
                         unsigned int dirid, unsigned short accessmode,
                         unsigned short bitmap, const char *filename,
                         char *frame, size_t size);
int afp_delete_request(struct afp_volume *volume, unsigned int dirid,
                       const char *pathname, char *frame, size_t size);
int afp_moveandrename_request(struct afp_volume *volume, unsigned int src_did,
                              unsigned int dst_did, const char *src_path,
                              const char *dst_path, const char *new_name,
                              char *frame, size_t size);
int afp_exchangefiles_request(struct afp_volume *volume, unsigned int src_did,
                              unsigned int dst_did, const char *src_path,
                              const char *dst_path, char *frame, size_t size);
int afp_copyfile_request(struct afp_volume *volume, unsigned int srcdid,
                         const char *srcname, unsigned int dstdid,
                         const char *dstname, char *frame, size_t size);
int afp_setparams_request(struct afp_volume *volume, uint8_t command,
                          unsigned int dirid, const char *pathname,
                          unsigned short bitmap, const struct afp_dirent *e,
                          char *frame, size_t size);

int parse_reply_block(struct afp_server *server, const char *buf,
                      size_t size, unsigned char isdir,
                      unsigned int filebitmap, unsigned int dirbitmap,
                      struct afp_dirent *e, char *name, size_t name_len);
int afp_file_params_reply(struct afp_server *server, char *buf,
                          unsigned int size, struct afp_dirent *e, char *name,
                          size_t name_size);

int afp_reply(unsigned short subcommand, struct afp_server * server,
              void *other);

int afp_opendt_reply(struct afp_server *server, char *buf, unsigned int size,
                     void *other);

int afp_getcomment_reply(struct afp_server *server, char *buf,
                         unsigned int size, void *other);

int afp_geticon_reply(struct afp_server *server, char *buf, unsigned int size,
                      void *other);
int afp_geticoninfo_reply(struct afp_server *server, char *buf,
                          unsigned int size, void *other);
int afp_getappl_reply(struct afp_server *server, char *buf,
                      unsigned int size, void *other);

int afp_login_reply(struct afp_server *server, char *buf, unsigned int size,
                    void *other);

int afp_changepassword_reply(struct afp_server *server, char *buf,
                             unsigned int size, void *other);

int afp_getsessiontoken_reply(struct afp_server *server, char *buf,
                              unsigned int size, void *other);

int afp_getsrvrparms_reply(struct afp_server *server, char *msg,
                           unsigned int size, void *other);

int afp_getsrvrmsg_reply(struct afp_server *server, char *buf,
                         unsigned int size, void *other);

int afp_mapname_reply(struct afp_server *server, char *buf, unsigned int size,
                      void *other);

int afp_mapid_reply(struct afp_server *server, char *buf, unsigned int size,
                    void *other);

int afp_getuserinfo_reply(struct afp_server *server, char *buf,
                          unsigned int size, void *other);

int afp_volopen_reply(struct afp_server *server, char *buf, unsigned int size,
                      void *ignored);

int afp_getfiledirparms_reply(struct afp_server *server, char *buf,
                              unsigned int size, void *other);

int afp_enumerate_reply(struct afp_server *server, char *buf,
                        unsigned int size, void *other);

int afp_enumerateext2_reply(struct afp_server *server, char *buf,
                            unsigned int size, void *other);

int afp_getvolparms_reply(struct afp_server *server, char *buf,
                          unsigned int size, void *other);

int afp_openfork_reply(struct afp_server *server, char *buf, unsigned int size,
                       void *x);

int afp_createdir_reply(struct afp_server * server, char *buf,
                        unsigned int len, void *dir_p);

int afp_read_reply(struct afp_server *server, char *buf, unsigned int size,
                   void *other);

int afp_readext_reply(struct afp_server *server, char *buf, unsigned int size,
                      void *other);

int afp_write_reply(struct afp_server *server, char *buf, unsigned int size,
                    void *other);

int afp_writeext_reply(struct afp_server *server, char *buf, unsigned int size,
                       void *other);

int afp_byterangelock_reply(struct afp_server *server, char *buf,
                            unsigned int size, void *x);

int afp_byterangelockext_reply(struct afp_server *server, char *buf,
                               unsigned int size, void *x);

int afp_listextattrs_reply(struct afp_server *server, char *buf,
                           unsigned int size, void *x);

int afp_getextattr_reply(struct afp_server *server, char *buf,
                         unsigned int size, void *other);

#endif
