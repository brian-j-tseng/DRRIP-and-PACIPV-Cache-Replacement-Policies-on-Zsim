# CSCE 614 Cache Replacement Project - Team 17

This project utilizes the **zsim** simulator to explore and evaluate advanced cache replacement policies. The goal is to implement, verify, and benchmark **SRRIP** (Static Re-Reference Interval Prediction), **DRRIP** (Dynamic Re-Reference Interval Prediction), and **PACIPV** (Prefetch-Aware Cache Insertion Policy Vector) against standard policies like **LRU** and **LFU**.

**Paper Sources:**

- **Simulator:** _ZSim: Fast and Accurate Microarchitectural Simulation of Thousand-Core Systems_, Sanchez and Kozyrakis, ISCA-40, June 2013.
- **RRIP Policy:** _High Performance Cache Replacement Using Re-Reference Interval Prediction (RRIP)_, Aamer Jaleel, Kevin B. Theobald, Simon C. Steely Jr., and Joel Emer, ISCA 2010.
- **PACIPV Policy:** _Light-weight Cache Replacement for Instruction Heavy Workloads_, Saba Mostofi, Krishnam Tibrewala, Setu Gupta, Elvira Teran, and Daniel A. Jiménez.

## Repository Layout

- **`zsim/`**: Main simulator source code.
- **`zsim/src/`**: C++ sources for cache policies and simulator components.
  - **`init.cpp`**: Registers and instantiates replacement policies.
  - **`ipv_repl.h`**: Implementation of the **PACIPV** policy.
  - **`rrip_repl.h`**: Implementations of **SRRIP** and **DRRIP** policies.
- **`hw4runscript`**: Script used to execute benchmarks.
- **`benchmarks/`**: Benchmark suites (e.g., PARSEC, SPEC CPU) used for evaluation.
- **`outputs/`**: Directory where simulation results (`zsim.out`) are stored.
- **`scripts/`**: Python scripts for data analysis and graph generation.
- **`metrics_summary.xlsx`**: Aggregated metrics used for plotting.

## Modified Files & Implementation Details

The following files in `zsim/src/` were modified to add the required policies:

- **`ipv_repl.h`**

  - Implements the `PACIPVReplPolicy` class.
  - Contains logic for Insertion/Promotion Vectors (IPV) for demand and prefetch requests, managing RRPV updates based on spectral analysis.

- **`rrip_repl.h`**

  - Implements `SRRIPReplPolicy` (Static RRIP) with Hit Priority and frequency-based insertion.
  - Implements `DRRIPReplPolicy` (Dynamic RRIP) utilizing Set Dueling to switch between SRRIP and BRRIP.

- **`init.cpp`**
  - Updates `BuildCacheBank` to parse configuration strings `SRRIP`, `DRRIP`, and `PACIPV` and instantiate the corresponding policy objects.

## Setup

1. Unzip benchmarks (from repo root):

```
zip -F benchmarks.zip --out single-benchmark.zip && unzip single-benchmark.zip && mkdir benchmarks/parsec-2.1/inputs/streamcluster
```

2. To set up the Python environment for the first time, run the following commands.

```
$ python -m venv venv
$ source venv/bin/activate
$ pip install scons
```

3. Everytime you want to build or run zsim, you need to setup the environment variables first.

```
$ source venv/bin/activate
$ source setup_env
```

4. Compile zsim

```
$ cd zsim
$ scons -j4
```

You need to compile the code each time you make a change.

## 7. Running the Program

Use the provided script to run benchmarks with different replacement policies.

1. Navigate to the `zsim` directory and ensure the config files and `hw4runscript` are present.
2. Run the script:

```bash
./hw4runscript <suite> <benchmark> <repl policy>
```

**Example:**

```bash
./hw4runscript SPEC bzip2 LRU
```

**Checking Results:** After the simulation completes, check the `outputs` directory. The main results file is `zsim.out`.

## Generating Graphs

- Data source: `metrics_summary.xlsx` contains aggregated simulation metrics.
- Process: A Python automation script parses the Excel data and generates bar charts comparing SRRIP, DRRIP, and PACIPV against LRU and LFU (IPC, MPKI, Hit Rates).

## Artifacts

#### For more information, check `/report.pdf`
