# spdm-emu-transport-bridge

This repository provides a simple bridge application that connects the [DMTF/spdm-emu](https://github.com/dmtf/spdm-emu) client socket to an actual physical transport layer.
Currently, only the DOE transport layer is supported.

## build

``` bash
g++ -std=c++11 -Wall -Wextra -O2 spdm_emu_transport_bridge.cpp -o spdm_emu_transport_bridge
```

or

``` bash
mkdir build
cd build
cmake ..
cmake --build .
```
