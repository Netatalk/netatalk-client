# Optional: a build host without Perl installs the tool and registers no test.
perl = find_program('perl', required: false, version: '>=5.14')
sbindir = install_prefix / get_option('sbindir')
libexecdir = install_prefix / get_option('libexecdir')

client_diag_helper = files('netatalk_client_diag.pl')

# Single-quoted shell words: a prefix may hold a space or a quote.
client_diag_conf = configuration_data()
foreach key, path : {
    'HELPER_SH': libexecdir / 'netatalk-client' / 'netatalk_client_diag.pl',
    'PERL_SH': perl.found() ? perl.full_path() : 'perl',
}
    client_diag_conf.set(key, '\'' + path.replace('\'', '\'\\\'\'') + '\'')
endforeach

configure_file(
    input: 'netatalk-client-diag.sh',
    output: 'netatalk-client-diag',
    configuration: client_diag_conf,
    install: true,
    install_dir: sbindir,
    install_mode: 'rwxr-xr-x',
)

install_data(
    client_diag_helper,
    install_dir: libexecdir / 'netatalk-client',
    install_mode: 'rw-r--r--',
)
