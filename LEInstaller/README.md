# Retired managed installer

This .NET Framework installer is retained only as historical source. It is excluded from the active solution and packaging scripts. Do not build, package or run it for the maintained version.

`Installer/LocaleEmulator.iss` replaces it. The new installer registers only the native x64 shell extension, preserves user profiles, rolls back failed registration, and does not clear `Zone.Identifier` from the installation directory.
