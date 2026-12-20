# JitterTrap for OpenWrt

Two packages, built from the checkout this directory is in:

- `jittertrap`: the server and web UI, a procd service in a jail, off until
  enabled in `/etc/config/jittertrap`. It leaves out WebRTC video playback.
- `luci-app-jittertrap`: a settings page under Services → JitterTrap.

## Building with the SDK container

The release workflow builds them for OpenWrt 25.12 this way. Pick the image
for your architecture (`DISTRIB_ARCH` in the router's `/etc/openwrt_release`):

    mkdir -m 777 dist
    podman run --rm -v "$PWD:/src:ro" -v "$PWD/dist:/out" \
      docker.io/openwrt/sdk:mips_24kc-25.12.6 /src/scripts/build-openwrt.sh /out

## Building in your own SDK or buildroot

Add this directory as a feed, then build the packages as usual:

    echo "src-link jittertrap /path/to/jittertrap/contrib/openwrt" >> feeds.conf
    ./scripts/feeds update jittertrap
    ./scripts/feeds install jittertrap luci-app-jittertrap
    make package/jittertrap/compile package/luci-app-jittertrap/compile

The package builds the source three levels up from its Makefile, so keep the
feed in a JitterTrap checkout rather than copying it out.
