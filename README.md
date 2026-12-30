# FAR

FAR (Fail-slow-Aware Repair) selects between local and global repair to reduce degraded read latency in locally repairable codes (LRCs). FAR+1 and FAR+2 use redundant reads and delayed backup repair to tolerate undetected slow helpers.

The prototype supports A-LRC, A-LRC+1, O-LRC, and U-LRC.

## Build

On Linux, install a C++20 compiler, CMake 3.18 or later, yalantinglibs, Jerasure, GF-Complete, and TinyXML2.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
```

## Local example

The supplied `config.ini` uses A-LRC (6, 2, 2). With the default `clusterinfo.xml`, run each group below in a separate Bash terminal, in order, from the repository root.

```bash
# Terminal 1. Start 24 storage nodes with D1 running slowly.
export ECPROJECT_READ_BANDWIDTH_MIBPS=50
for port in {17602..17623}; do
  ./build/run_datanode 127.0.0.1 "$port" &
done
ECPROJECT_READ_BANDWIDTH_MIBPS=25 ECPROJECT_READ_DELAY_MS=20 \
  ./build/run_datanode 127.0.0.1 17601 &
./build/run_datanode 127.0.0.1 17600

# Terminal 2. Select far, far+1, or far+2.
DEGRADED_READ_PATH=far ./build/run_proxy 127.0.0.1 50005

# Terminal 3
./build/run_coordinator

# Terminal 4
./build/run_client config.ini
```

At the client prompts, enter `0`, `0`, and `131072` to read 128 KiB from the start of D0. Once `FAR_STRIPE_READY` appears, press Ctrl+C in terminal 1 to stop D0. In terminal 4, enter `proxy 1 1` to issue one degraded read with D1 marked as slow.
