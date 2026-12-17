IDENTIFIER = 'org.darwin.development.sony-ui-control'
ENTITLEMENTS = frozenset({'com.apple.private.hid.client.event-monitor',
                          'com.apple.private.hid.client.admin',
                          'com.apple.private.hid.client.debug-tool',
                          'com.apple.private.hid.client.event-dispatch',
                          'com.apple.hid.system.user-access-service',
                          'com.apple.private.logging.admin',
                          'com.apple.private.logging.diagnostic',
                          'com.apple.private.logging.stream'})

ENTITLEMENTS = ENTITLEMENTS | frozenset({'com.apple.posterboardservices.data-store.accessSwitcherConfiguration', 'com.apple.appstored.install-apps', 'com.apple.backboardd.replacesystemapp', 'com.apple.posterboardservices.data-store.snapshot', 'com.apple.springboard.wallpaper.get', 'com.apple.paperboard.wallpaper-service', 'com.apple.private.MobileContainerManager.allowed', 'com.apple.appstored.install-system-apps', 'com.apple.lsapplicationworkspace.rebuildappdatabases', 'com.apple.private.coreservices.canmaplsdatabase', 'com.apple.posterboardservices.data-store.mutateSwitcherConfiguration', 'com.apple.private.InstallCoordination.allowed', 'com.apple.private.mobileinstall.allowedSPI', 'com.apple.posterboardservices.data-store', 'com.apple.security.system-container', 'com.apple.posterboardui.externalEditing', 'com.apple.springboard.addsNewIconsToHomeScreen', 'com.apple.frontboard.launchapplications'})
ARRAY_ENTITLEMENTS = {'com.apple.private.mobileinstall.allowedSPI': ('InstallForDataMigrator', 'InstallForLaunchServices', 'LookupSystemAppState')}
import sys as _sys
_signer = _sys.modules.get("macho_development_sign")
if _signer is not None:
    _signer.NATIVE_TOOL_ARRAY_ENTITLEMENTS[IDENTIFIER] = ARRAY_ENTITLEMENTS
