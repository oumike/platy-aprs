# Build image for the CardputerZero (Debian 13 trixie, aarch64). Same release
# as the device, so the binaries link against the glibc they will run on.
# xvfb, xdotool, imagemagick and the fonts are for screenshots of the desktop app
# (linux/gtk/screenshots.sh).
FROM debian:trixie
RUN apt-get update \
 && apt-get install -y --no-install-recommends build-essential cmake git ca-certificates \
    libmbedtls-dev libglib2.0-dev libgtk-3-dev pkg-config file \
    xvfb xauth xdotool imagemagick fonts-dejavu-core adwaita-icon-theme librsvg2-common \
 && rm -rf /var/lib/apt/lists/*
