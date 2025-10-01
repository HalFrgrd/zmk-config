### ZMK config
- builds in github actions or
- locally builds in the zmk docker container:
    - open the folder in vscode and get vscode to start the container
    - `west build --build-dir ./build_left -b nice_nano_v2 -- -DSHIELD=hal9000_left -DZMK_CONFIG="/workspaces/zmk-config/config"`
    - then you can copy it from the image to the uf2 device with: `docker cp clever_elgamal:/workspaces/zmk/app/build_left/zephyr/zmk.uf2  /media/hal/NICENANO`
    - or start this command with the keyboard then put it into bootloader mode: `sleep 10 && docker cp clever_elgamal:/workspaces/zmk/app/build_left/zephyr/zmk.uf2  /media/hal/NICENANO`
    - make you build and flash the correct side!
- sometimes you need to flash the `settings reset.uf2` file. e.g. to pick bluetooth name changes.

I've made it use a nicenanov2 as a dongle. Bluetooth connection to computers can be flaky / not available at BIOS or startup. I have the single connected via USB to the computer. so the keyboard acts as a simple USB keyboard according to the computer. 
