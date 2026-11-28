if perl.found()
    test(
        'netatalk-client-diag helper',
        perl,
        args: [
            files('test_netatalk_client_diag.t'),
            client_diag_helper,
        ],
        protocol: 'tap',
        verbose: true,
    )
endif
