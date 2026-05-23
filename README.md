# cuda-emulator

CUDA emulator. Lets CUDA-style kernels run on the host without an NVIDIA GPU.

Built on `dans-core` for shared foundation headers. CMake prefers a local
sibling checkout at `../dans-core` and otherwise fetches `dans-core` at
`v0.2.0`.

## Build and run

```
./run.sh
```

Configures the build dir on first run, builds the `dans_cuemu` target, and
runs it.
