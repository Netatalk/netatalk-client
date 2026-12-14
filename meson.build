project(
    'netatalk-client',
    'c',
    version: '1.0.0',
    license: 'GPLv2',
    default_options: ['warning_level=3', 'werror=true', 'c_std=c11'],
    meson_version: '>=0.62',
)

cc = meson.get_compiler('c')
host_os = host_machine.system()
pkg = import('pkgconfig')
uname = find_program('uname', required: false)

pkgconfig_bin = find_program('pkg-config', 'pkgconf', required: false)
if not pkgconfig_bin.found()
    warning(
        'The configure step found no pkg-config, so it cannot detect libfuse, '
        + 'libedit, or avahi-client, and finds libgcrypt only through '
        + 'libgcrypt-config. Install pkg-config (pkgconf), then run: '
        + 'meson setup --reconfigure '
        + meson.project_build_root(),
    )
endif
uname_stdout = run_command(uname, '-a', check: false).stdout().strip()

install_prefix = get_option('prefix')
bindir = install_prefix / get_option('bindir')
libdir = install_prefix / get_option('libdir')
mandir = install_prefix / get_option('mandir')
datadir = install_prefix / get_option('datadir')
includedir = install_prefix / get_option('includedir')

# The Solaris runtime linker does not search /usr/local/lib by default. Keep
# installed binaries and libraries pointed at Meson's configured library dir.
install_runtime_path = host_os == 'sunos' ? libdir : ''

libsearch_dirs = []
include_dirs = []
cflags = [
    '-DNETATALK_CLIENT_VERSION="' + meson.project_version() + '"',
    '-DBINDIR="' + bindir + '"',
    '-D_FILE_OFFSET_BITS=64',
]

if 'afp' in get_option('enable-debugging')
    cflags += '-DDEBUG_AFP_LOOP'
endif

if 'dsi' in get_option('enable-debugging')
    cflags += '-DDEBUG_DSI'
endif

if host_os == 'linux'
    cflags += '-D_GNU_SOURCE'
elif host_os == 'sunos'
    # illumos/Solaris hides POSIX and system extension declarations (including
    # sigaction(), strnlen(), and strlcpy()) when compiling in strict C mode.
    cflags += '-D__EXTENSIONS__'
    if uname.found() and uname_stdout.to_lower().contains('omnios')
        libsearch_dirs += '/opt/local/lib'
        include_dirs += ['/opt/local/include']
    endif
elif host_os in ['dragonfly', 'freebsd', 'openbsd']
    libsearch_dirs += '/usr/local/lib'
    include_dirs += ['/usr/local/include']
elif host_os == 'netbsd'
    libsearch_dirs += '/usr/pkg/lib'
    include_dirs += ['/usr/pkg/include']
endif

readline_dep = cc.find_library('readline', dirs: libsearch_dirs, required: false)
editline_dep = dependency('libedit', required: false)
pthread_dep = dependency('threads')
libbsd_dep = cc.find_library('bsd', dirs: libsearch_dirs, required: false)

root_dependencies = [pthread_dep]
cmdline_dependencies = []

libedit_readline_header = ''
if editline_dep.found()
    if cc.has_header('editline/readline.h', dependencies: editline_dep)
        libedit_readline_header = 'editline/readline.h'
    elif cc.has_header('readline.h', dependencies: editline_dep)
        libedit_readline_header = 'readline.h'
    endif
endif

if host_os == 'sunos'
    # illumos/Solaris provides socket(), getaddrinfo(), and related interfaces
    # in libsocket rather than libc.
    root_dependencies += cc.find_library('socket', required: true)
endif

if libedit_readline_header != ''
    cmdline_dependencies += editline_dep
    cflags += '-DHAVE_LIBEDIT'
    if libedit_readline_header == 'editline/readline.h'
        cflags += '-DHAVE_EDITLINE_READLINE_H'
    endif
elif readline_dep.found()
    cmdline_dependencies += readline_dep
    cflags += '-DHAVE_LIBREADLINE'
endif

if libbsd_dep.found()
    root_dependencies += libbsd_dep
    cflags += '-DHAVE_LIBBSD'
endif

if cc.has_function(
    'explicit_bzero',
    prefix: '#include <strings.h>',
    args: cflags,
)
    cflags += '-DHAVE_EXPLICIT_BZERO'
elif cc.has_function(
    'memset_explicit',
    prefix: '#include <string.h>',
    args: cflags,
)
    cflags += '-DHAVE_MEMSET_EXPLICIT'
endif

# The user a daemon socket's listener runs as; Linux has SO_PEERCRED instead.
# OpenBSD declares getpeereid() in sys/socket.h, the others in unistd.h.
if cc.has_function(
    'getpeereid',
    prefix: '#include <sys/types.h>\n#include <sys/socket.h>\n#include <unistd.h>',
    args: cflags,
)
    cflags += '-DHAVE_GETPEEREID'
elif cc.has_function(
    'getpeerucred',
    prefix: '#include <ucred.h>',
    args: cflags,
)
    cflags += '-DHAVE_GETPEERUCRED'
endif

gcrypt_dep = dependency('libgcrypt', version: '>=1.6.0', required: false)
# Linux libfuse headers can trigger pedantic warnings (e.g. libfuse 3.17).
# Preserve normal include precedence elsewhere: on macOS, -isystem lets
# /usr/local/include/fuse.h (a FUSE 2 shim) shadow the FUSE 3 headers.
fuse_include_type = host_os == 'linux' ? 'system' : 'preserve'
fuse_dep = dependency(
    'fuse3',
    version: '>=3.0.0',
    required: false,
    include_type: fuse_include_type,
)
if not fuse_dep.found() or get_option('force-fuse-v2')
    fuse_dep = dependency(
        'fuse',
        version: '>=2.9.0',
        required: false,
        include_type: fuse_include_type,
    )
endif

# The macFUSE installer is not relocatable: its libraries and pkg-config files
# live under /usr/local on every Mac, while MacPorts' pkg-config searches only
# /opt/local. Ask pkg-config again with macFUSE's directory before giving up.
macfuse_pkgconfig_dir = '/usr/local/lib/pkgconfig'
if host_os == 'darwin' and not fuse_dep.found() and pkgconfig_bin.found()
    macfuse_names = get_option('force-fuse-v2') ? ['fuse'] : ['fuse3', 'fuse']
    foreach macfuse_name : macfuse_names
        if fuse_dep.found()
            continue
        endif
        macfuse_version = run_command(
            pkgconfig_bin,
            '--modversion', macfuse_name,
            env: {'PKG_CONFIG_PATH': macfuse_pkgconfig_dir},
            check: false,
        )
        if macfuse_version.returncode() != 0
            continue
        endif
        macfuse_version = macfuse_version.stdout().strip()
        macfuse_wanted = macfuse_name == 'fuse3' ? '>=3.0.0' : '>=2.9.0'
        if not macfuse_version.version_compare(macfuse_wanted)
            continue
        endif
        fuse_dep = declare_dependency(
            compile_args: run_command(
                pkgconfig_bin,
                '--cflags', macfuse_name,
                env: {'PKG_CONFIG_PATH': macfuse_pkgconfig_dir},
                check: true,
            ).stdout().split(),
            link_args: run_command(
                pkgconfig_bin,
                '--libs', macfuse_name,
                env: {'PKG_CONFIG_PATH': macfuse_pkgconfig_dir},
                check: true,
            ).stdout().split(),
            version: macfuse_version,
        )
        message(
            'Using @0@ @1@ from @2@'.format(
                macfuse_name,
                macfuse_version,
                macfuse_pkgconfig_dir,
            ),
        )
    endforeach
endif

with_afpcmd = readline_dep.found() or libedit_readline_header != ''
with_fuse = get_option('enable-fuse') and fuse_dep.found()
with_crypt = gcrypt_dep.found()
with_perf_tools = get_option('with-testsuite') and host_os == 'linux'

if get_option('enable-fuse') and not with_fuse
    warning(
        'The configure step found neither fuse3 >= 3.0.0 nor fuse >= 2.9.0, so the '
        + 'build will omit afpfsd, mount_afpfs, and the afpc fs commands. Install '
        + 'libfuse 3, or macFUSE on macOS, then run: meson setup --reconfigure '
        + meson.project_build_root(),
    )
endif

if not with_afpcmd
    warning(
        'The configure step found neither readline nor libedit, so the build will '
        + 'omit afpcmd. Install one of them, then run: meson setup --reconfigure '
        + meson.project_build_root(),
    )
endif

# Check for Zeroconf discovery support. Prefer DNS-SD in the default link
# environment (libSystem on macOS) before looking for a separate library.
zeroconf_option = get_option('zeroconf')
zeroconf_backend_option = get_option('zeroconf-backend')
avahi_dep = dependency('avahi-client', required: false)
dnssd_dependencies = []
have_dnssd_header = cc.has_header('dns_sd.h')

have_dnssd = (
    have_dnssd_header
    and cc.has_function(
        'DNSServiceBrowse',
        prefix: '#include <dns_sd.h>',
    )
)

if have_dnssd_header and not have_dnssd
    dnssd_lib = cc.find_library('dns_sd', required: false)
    if dnssd_lib.found()
        have_dnssd = cc.has_function(
            'DNSServiceBrowse',
            prefix: '#include <dns_sd.h>',
            dependencies: dnssd_lib,
        )
        if have_dnssd
            dnssd_dependencies += dnssd_lib
        endif
    endif
endif

have_dnssd_getaddrinfo = (
    have_dnssd
    and cc.has_function(
        'DNSServiceGetAddrInfo',
        prefix: '#include <dns_sd.h>',
        dependencies: dnssd_dependencies,
    )
)

zeroconf_backend = 'stub'
zeroconf_dependencies = []
zeroconf_cargs = []

if not zeroconf_option.disabled()
    if zeroconf_backend_option == 'avahi'
        if avahi_dep.found()
            zeroconf_backend = 'avahi'
            zeroconf_dependencies += avahi_dep
        elif zeroconf_option.enabled()
            error(
                'Avahi Zeroconf backend requested but avahi-client was not found',
            )
        endif
    elif zeroconf_backend_option == 'dnssd'
        if have_dnssd
            zeroconf_backend = 'dnssd'
            zeroconf_dependencies += dnssd_dependencies
        elif zeroconf_option.enabled()
            error(
                'DNS-SD Zeroconf backend requested but dns_sd.h or DNSServiceBrowse was not found',
            )
        endif
    elif host_os == 'darwin'
        if have_dnssd
            zeroconf_backend = 'dnssd'
            zeroconf_dependencies += dnssd_dependencies
        elif avahi_dep.found()
            zeroconf_backend = 'avahi'
            zeroconf_dependencies += avahi_dep
        endif
    else
        if avahi_dep.found()
            zeroconf_backend = 'avahi'
            zeroconf_dependencies += avahi_dep
        elif have_dnssd
            zeroconf_backend = 'dnssd'
            zeroconf_dependencies += dnssd_dependencies
        endif
    endif
endif

with_zeroconf = zeroconf_backend != 'stub'

if zeroconf_backend == 'dnssd' and have_dnssd_getaddrinfo
    zeroconf_cargs += '-DHAVE_DNSSD_GETADDRINFO'
endif

if zeroconf_option.enabled() and not with_zeroconf
    error('Zeroconf discovery enabled but neither Avahi nor DNS-SD is available')
endif

# Check for extended attribute headers (platform-dependent)
if cc.has_header('sys/xattr.h')
    cflags += '-DHAVE_SYS_XATTR_H'
endif
if cc.has_header('sys/extattr.h')
    cflags += '-DHAVE_SYS_EXTATTR_H'
endif
if cc.has_header('attr/xattr.h')
    cflags += '-DHAVE_ATTR_XATTR_H'
endif

if with_fuse
    fuse_version = fuse_dep.version()
    if fuse_version.version_compare('>=3.0.0')
        cflags += [
            '-DHAVE_LIBFUSE',
            '-DFUSE_USE_VERSION=35',
        ]
    else
        cflags += [
            '-DHAVE_LIBFUSE',
            '-DFUSE_USE_VERSION=29',
        ]
    endif

    # Detect FUSE capability: new readdir API with fuse_readdir_flags
    # This tests if enum fuse_readdir_flags type exists (FUSE 3.3+)
    fuse_readdir_flags_check = cc.compiles(
        '''
        #define FUSE_USE_VERSION 35
        #include <fuse.h>
        enum fuse_readdir_flags flags;
    ''',
        dependencies: fuse_dep,
        name: 'FUSE enum fuse_readdir_flags',
    )

    # Detect FUSE capability: new function signatures with struct fuse_file_info *fi parameter
    # This tests if a function with the new signature can be defined and used
    fuse_file_info_ops_check = cc.compiles(
        '''
        #define FUSE_USE_VERSION 35
        #include <fuse.h>

        int chown_func(const char *path, uid_t uid, gid_t gid,
                       struct fuse_file_info *fi) { return 0; }
        int chmod_func(const char *path, mode_t mode,
                       struct fuse_file_info *fi) { return 0; }
        int truncate_func(const char *path, off_t offset,
                          struct fuse_file_info *fi) { return 0; }
    ''',
        dependencies: fuse_dep,
        name: 'FUSE new function signatures with file_info',
    )

    # Detect FUSE capability: new rename API with flags parameter
    fuse_rename_flags_check = cc.compiles(
        '''
        #define FUSE_USE_VERSION 35
        #include <fuse.h>
        int rename_func(const char *from, const char *to,
                        unsigned int flags) { return 0; }
    ''',
        dependencies: fuse_dep,
        name: 'FUSE rename with flags parameter',
    )

    # Detect FUSE capability: new utimens API with file_info parameter
    fuse_utimens_fi_check = cc.compiles(
        '''
        #define FUSE_USE_VERSION 35
        #include <fuse.h>
        int utimens_func(const char *path, const struct timespec tv[2],
                         struct fuse_file_info *fi) { return 0; }
    ''',
        dependencies: fuse_dep,
        name: 'FUSE utimens with file_info parameter',
    )

    # Define FUSE_NEW_API if we have the new API capabilities
    # We consider it "new API" if all the new signatures are supported
    if fuse_readdir_flags_check and fuse_file_info_ops_check and fuse_rename_flags_check and fuse_utimens_fi_check
        cflags += '-DFUSE_NEW_API=1'
    else
        cflags += '-DFUSE_NEW_API=0'
    endif

    # From 3.4, libfuse passes copy_file_range(2) to the filesystem.
    if cc.has_member(
        'struct fuse_operations',
        'copy_file_range',
        prefix: '#define FUSE_USE_VERSION 35\n#include <fuse.h>',
        dependencies: fuse_dep,
    )
        cflags += '-DHAVE_FUSE_COPY_FILE_RANGE=1'
    endif

    # libfuse 3 tells the kernel to drop the attributes it holds for a path.
    if cc.has_function(
        'fuse_invalidate_path',
        prefix: '#define FUSE_USE_VERSION 35\n#include <fuse.h>',
        dependencies: fuse_dep,
    )
        cflags += '-DHAVE_FUSE_INVALIDATE_PATH=1'
    endif

    # libfuse 3.11 lets an open say that its close(2) needs no FLUSH.
    if cc.has_member(
        'struct fuse_file_info',
        'noflush',
        prefix: '#define FUSE_USE_VERSION 35\n#include <fuse.h>',
        dependencies: fuse_dep,
    )
        cflags += '-DHAVE_FUSE_NOFLUSH=1'
    endif
endif

incdir = include_directories(['.', 'include', include_dirs])

if with_crypt
    add_project_arguments('-DHAVE_LIBGCRYPT', language: 'c')
endif

subdir('common')
subdir('discovery')
subdir('lib')
subdir('daemon')

if with_fuse
    subdir('fuse')
endif

subdir('control')
subdir('cmdline')
subdir('contrib/bin_utils')
subdir('test')

subdir('include')

if get_option('enable-docs')
    subdir('docs')

    install_data(
        ['AUTHORS', 'COPYING', 'NEWS.md', 'README.md'],
        install_dir: datadir / 'doc' / 'netatalk-client',
    )
endif

summary_info = {
    'Build directory': meson.current_build_dir(),
    'Source path': meson.current_source_dir(),
}
summary(summary_info, bool_yn: true, section: 'Build environment:')

summary_info = {
    'Installation prefix': install_prefix,
    'Executable directory': bindir,
    'Library directory': libdir,
    'Manual page directory': mandir,
}
summary(summary_info, bool_yn: true, section: 'Directories:')

summary_info = {
    'Host CPU': host_machine.cpu_family(),
    'Host endianness': build_machine.endian(),
    'C compiler': cc.get_id(),
    'Build type': get_option('buildtype'),
    'Shared or static libraries': get_option('default_library'),
}
summary(summary_info, bool_yn: true, section: 'Compilation:')

summary_info = {
    'AFP control client': true,
    'AFP command line client': with_afpcmd,
    'AFP FUSE client': with_fuse,
    'Mount benchmark tools': with_perf_tools,
    'Encrypted UAMs': with_crypt,
    'Zeroconf discovery': with_zeroconf,
    'Zeroconf backend': zeroconf_backend,
}
summary(summary_info, bool_yn: true, section: 'Options:')
