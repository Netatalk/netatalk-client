---
type: C Header File
title: "lib/afp_protocol.h"
description: "AFP constants: commands, parameter bitmaps, and result codes."
resource: "https://github.com/Netatalk/netatalk-client/blob/main/lib/afp_protocol.h"
tags: ["lib"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T16:23:31+01:00 }
---

Part of the [lib](../lib.md) subsystem. Built from the commit recorded in [build](../../build.md).

# Includes

* [netatalk-client/types.h](../include/netatalk-client/types.h.md)
* System headers: `stddef.h`, `stdint.h`, `sys/types.h`, `unistd.h`

# Included by

* [cmdline/getstatus.c](../cmdline/getstatus.c.md)
* [daemon/stateless_ipc.h](../daemon/stateless_ipc.h.md)
* [fuse/fuse_fs.c](../fuse/fuse_fs.c.md)
* [lib/afp.c](afp.c.md)
* [lib/afp_internal.h](afp_internal.h.md)
* [lib/codepage.c](codepage.c.md)
* [lib/did.c](did.c.md)
* [lib/dsi.c](dsi.c.md)
* [lib/listing.c](listing.c.md)
* [lib/lowlevel.c](lowlevel.c.md)
* [lib/proto_attr.c](proto_attr.c.md)
* [lib/proto_desktop.c](proto_desktop.c.md)
* [lib/proto_directory.c](proto_directory.c.md)
* [lib/proto_files.c](proto_files.c.md)
* [lib/proto_fork.c](proto_fork.c.md)
* [lib/proto_map.c](proto_map.c.md)
* [lib/proto_server.c](proto_server.c.md)
* [lib/proto_volume.c](proto_volume.c.md)
* [lib/resource.c](resource.c.md)
* [lib/transport.c](transport.c.md)
* [lib/utils.c](utils.c.md)

# Typedefs and enums

* `enum (anonymous)`: `ByteRangeLock_Lock`, `ByteRangeLock_Unlock`
* `enum (anonymous)`: `kFPAttributeBit`, `kFPParentDirIDBit`, `kFPCreateDateBit`, `kFPModDateBit`, `kFPBackupDateBit`, `kFPFinderInfoBit`, `kFPLongNameBit`, `kFPShortNameBit`, `kFPNodeIDBit`, `kFPOffspringCountBit`, `kFPOwnerIDBit`, `kFPGroupIDBit`, `kFPAccessRightsBit`, `kFPProDOSInfoBit`, `kFPUTF8NameBit`, `kFPUnixPrivsBit`
* `enum (anonymous)`: `kFPBadVolPre222Bitmap`, `kFPBadVolBitmap`, `kFPVolAttributeBit`, `kFPVolSignatureBit`, `kFPVolCreateDateBit`, `kFPVolModDateBit`, `kFPVolBackupDateBit`, `kFPVolIDBit`, `kFPVolBytesFreeBit`, `kFPVolBytesTotalBit`, `kFPVolNameBit`, `kFPVolExtBytesFreeBit`, `kFPVolExtBytesTotalBit`, `kFPVolBlockSizeBit`
* `enum (anonymous)`: `kFPDataForkLenBit`, `kFPRsrcForkLenBit`, `kFPExtDataForkLenBit`, `kFPLaunchLimitBit`, `kFPExtRsrcForkLenBit`
* `enum (anonymous)`: `kFPShortName`, `kFPLongName`, `kFPUTF8Name`
* `enum (anonymous)`: `kFPSoftCreate`, `kFPHardCreate`
* `enum (anonymous)`: `kFPWriteInhibitBit`, `kFPRenameInhibitBit`, `kFPDeleteInhibitBit`
* `enum (anonymous)`: `kLoginWithoutID`, `kLoginWithID`, `kReconnWithID`, `kLoginWithTimeAndID`, `kReconnWithTimeAndID`, `kRecon1Login`, `kRecon1ReconnectLogin`, `kRecon1RefreshToken`, `kGetKerberosSessionKey`
* `enum (anonymous)`: `kNameToUserID`, `kNameToGroupID`, `kUTF8NameToUserID`, `kUTF8NameToGroupID`, `kUTF8NameToUserUUID`, `kUTF8NameToGroupUUID`
* `enum (anonymous)`: `kReadOnly`, `kHasVolumePassword`, `kSupportsFileIDs`, `kSupportsCatSearch`, `kSupportsBlankAccessPrivs`, `kSupportsUnixPrivs`, `kSupportsUTF8Names`, `kNoNetworkUserIDs`, `kDefaultPrivsFromParent`, `kNoExchangeFiles`, `kSupportsExtAttrs`, `kSupportsACLs`, `kCaseSensitive`, `kSupportsTMLockSteal`
* `enum (anonymous)`: `kSupportsCopyfile`, `kSupportsChgPwd`, `kDontAllowSavePwd`, `kSupportsSrvrMsg`, `kSrvrSig`, `kSupportsTCP`, `kSupportsSrvrNotify`, `kSupportsReconnect`, `kSupportsDirServices`, `kSupportsUTF8SrvrName`, `kSupportsUUIDs`, `kSupportsExtSleep`, `kSupportsSuperClient`
* `enum (anonymous)`: `kUserIDToName`, `kGroupIDToName`, `kUserIDToUTF8Name`, `kGroupIDToUTF8Name`, `kUserUUIDToUTF8Name`, `kGroupUUIDToUTF8Name`
* `enum (anonymous)`: `kXAttrNoFollow`, `kXAttrCreate`, `kXAttrReplace`
* `enum AFPFunction`: `afpByteRangeLock`, `afpCloseVol`, `afpCloseDir`, `afpCloseFork`, `afpCopyFile`, `afpCreateDir`, `afpCreateFile`, `afpDelete`, `afpEnumerate`, `afpFlush`, `afpFlushFork`, `afpGetForkParms`, `afpGetSrvrInfo`, `afpGetSrvrParms`, `afpGetVolParms`, `afpLogin`, `afpLoginCont`, `afpLogout`, `afpMapID`, `afpMapName`, `afpMoveAndRename`, `afpOpenVol`, `afpOpenDir`, `afpOpenFork`, `afpRead`, `afpRename`, `afpSetDirParms`, `afpSetFileParms`, `afpSetForkParms`, `afpSetVolParms`, `afpWrite`, `afpGetFileDirParms`, `afpSetFileDirParms`, `afpChangePassword`, `afpGetUserInfo`, `afpGetSrvrMsg`, `afpCreateID`, `afpDeleteID`, `afpResolveID`, `afpExchangeFiles`, `afpCatSearch`, `afpOpenDT`, `afpCloseDT`, `afpGetIcon`, `afpGetIconInfo`, `afpAddAPPL`, `afpRemoveAPPL`, `afpGetAPPL`, `afpAddComment`, `afpRemoveComment`, `afpGetComment`, `afpByteRangeLockExt`, `afpReadExt`, `afpWriteExt`, `afpGetAuthMethods`, `afpLoginExt`, `afpGetSessionToken`, `afpDisconnectOldSession`, `afpEnumerateExt`, `afpCatSearchExt`, `afpEnumerateExt2`, `afpGetExtAttr`, `afpSetExtAttr`, `afpRemoveExtAttr`, `afpListExtAttrs`, `afpGetACL`, `afpSetACL`, `afpAccess`, `afpSpotlightRPC`, `afpSyncDir`, `afpSyncFork`, `afpZzzzz`, `afpAddIcon`
* `enum afpmessage_t`: `AFPMESG_LOGIN`, `AFPMESG_SERVER`

# Macros

* Undocumented: `AFPATTN_CRASH`, `AFPATTN_MESG`, `AFPATTN_NORECONNECT`, `AFPATTN_NOTIFY`, `AFPATTN_SHUTDOWN`, `AFPATTN_TIME`, `AFPATTN_VOLCHANGED`, `AFP_FORKTYPE_DATA`, `AFP_FORKTYPE_RESOURCE`, `AFP_GETSRVRMSG_GETMSG`, `AFP_GETSRVRMSG_UTF8`, `AFP_HOSTNAME_LEN`, `AFP_LEGACY_MAX_USERNAME_BYTES`, `AFP_LOGINMESG_LEN`, `AFP_MACHINETYPE_LEN`, `AFP_MAX_AFP2_FILESIZE`, `AFP_MAX_PASSWORD_LEN`, `AFP_MAX_USERNAME_LEN`, `AFP_MAX_UTF8_NAME_CHARS`, `AFP_MAX_UTF8_PATH_BYTES`, `AFP_MAX_UTF8_PATH_STORAGE`, `AFP_MAX_VERSION_LENGTH`, `AFP_MOUNTPOINT_LEN`, `AFP_OPENFORK_ALLOWREAD`, `AFP_OPENFORK_ALLOWWRITE`, `AFP_OPENFORK_DENYREAD`, `AFP_OPENFORK_DENYWRITE`, `AFP_ROOT_DID`, `AFP_SERVER_ICON_LEN`, `AFP_SERVER_NAME_LEN`, `AFP_SERVER_NAME_UTF8_LEN`, `AFP_SIGNATURE_LEN`, `AFP_TEXT_ENCODING_UTF8`, `AFP_TOKEN_MAX_LEN`, `AFP_UAM_LENGTH`, `AFP_VOLPASS_LEN`, `AFP_VOLUME_NAME_LEN`, `AFP_VOLUME_NAME_UTF8_LEN`, `AFP_VOL_FIXED`, `AFP_VOL_FLAT`, `AFP_VOL_VARIABLE`, `AFP_WRITE_FROM_END`, `AFP_ZONE_LEN`, `HasConfigInfo`, `HasPassword`, `kASPSessClosed`, `kFPAccessDenied`, `kFPAuthContinue`, `kFPBadIDErr`, `kFPBadUAM`, `kFPBadVersNum`, `kFPBitmapErr`, `kFPCallNotSupported`, `kFPCantMove`, `kFPCantRename`, `kFPCatalogChanged`, `kFPContainsSharedErr`, `kFPDenyConflict`, `kFPDiffVolErr`, `kFPDirNotEmpty`, `kFPDirNotFound`, `kFPDiskFull`, `kFPDiskQuotaExceeded`, `kFPEOFErr`, `kFPFileBusy`, `kFPFlatVol`, `kFPGetUserInfo_PRI_GROUPID`, `kFPGetUserInfo_USER_ID`, `kFPIDExists`, `kFPIDNotFound`, `kFPIconTypeError`, `kFPInsideSharedErr`, `kFPInsideTrashErr`, `kFPItemNotFound`, `kFPLockErr`, `kFPMiscErr`, `kFPNoErr`, `kFPNoMoreLocks`, `kFPNoMoreSessions`, `kFPNoServer`, `kFPObjectExists`, `kFPObjectLocked`, `kFPObjectNotFound`, `kFPObjectTypeErr`, `kFPParamErr`, `kFPPwdExpiredErr`, `kFPPwdNeedsChangeErr`, `kFPPwdPolicyErr`, `kFPPwdSameErr`, `kFPPwdTooShortErr`, `kFPRangeNotLocked`, `kFPRangeOverlap`, `kFPSameObjectErr`, `kFPServerGoingDown`, `kFPSessClosed`, `kFPTooManyFilesOpen`, `kFPUserNotAuth`, `kFPVolLocked`, `kUserCanRead`, `kUserCanWrite`, `kUserIsOwner`
