# EcoFlex-HDP+

An FPGA platform for hyperdimensional computing (HDC) with an instruction sequencer.

EcoFlex-HDP+ extends [EcoFlex-HDP](https://github.com/yuya-isaka/EcoFlex-HDP), the HDC platform that Yuya Isaka designed and implemented and that was presented at DATE 2024. The HDC processing unit (HPU), the platform on the PYNQ-Z1 board, the software library, and the tests with the three recognition tasks are his work. This repository starts from his repository and keeps its commit history, so the first eleven commits are his. If you use this platform, please cite the DATE 2024 paper given in [Reference](#reference).

## EcoFlex-HDP

The following overview is that of the original repository.

> Hyperdimensional computing (HDC) can efficiently perform various cognitive tasks efficiently by mapping data to hyperdimensional vectors with thousands to tens of thousands of dimensions. However, the primary operations of HDC—Bind, Permutation, and Bound—need to be executed more efficiently on a standard CPU platform. This study introduces a novel computational platform, EcoFlex-HDP, specifically designed for HDC. EcoFlex-HDP exploits the parallelism and high memory access efficiency of HDC operations to achieve low computation time and energy consumption, outperforming the CPU. Furthermore, it can work cooperatively with a CPU, enabling integration with existing software, providing flexibility to apply new algorithms, and contributing to the development of an HDC ecosystem. Through experimental evaluations with a Cortex-A9 processor, HDC operations were shown to be accelerated by a maximum of 169 times. Furthermore, EcoFlex- HDP was confirmed to improve the energy–delay product by up to 13,469 times when training an image recognition task.

## What EcoFlex-HDP+ adds

| Addition | Main files |
|---|---|
| An instruction sequencer in the HPU. A short program of microinstructions (STEP, LOOP, ENDL, ADV, CNTSET, MASK, EMIT, HALT) produces the control signals of the HD cores, so the CPU sends only the program and the data. The program memory has 32 words and the data buffer has 64 bytes. The path on which the CPU sends the control signals is kept, and a bit of the control register selects between the two. | `src/main/seq.sv`, `lib/hdc_seq.h`, `lib/hdc_seq_progs.h` |
| One result for each sample within one transfer. With an option of EMIT, the HPU sends the result, clears the Bound unit, and continues with the next sample. Up to 4096 samples with 1024-bit vectors are encoded in one DMA transfer. | `src/main/seq.sv`, `src/main/stream_ctrl.sv`, `lib/hdc_v05.h` |
| Parameters for the vector length (tested on the board at 1024, 512, and 256 bits), the number of entries of the item memory (512 or 1024), and the width of the Bound counters. | `DIM`, `IAW`, and `CW` in `src/top.v` |
| A Permutation circuit that is correct for every rotation amount. The three tasks of EcoFlex-HDP use the amounts 0, 1, and 2, for which the original circuit is also correct. | `src/kit/permute.sv` |
| Programs, scripts, and results of the evaluation with the CARDIO, EMG, and UCIHAR datasets, including vectors trained on a PC and the power of the board read on a USB power meter. | `eval/` |

The RTL in `src/` is version 0.5. The HPU architecture with two HD cores of five threads each is unchanged.

## Directory structure

```
EcoFlex-HDP-plus/
|-- src/      HPU for the FPGA (SystemVerilog and Verilog), RTL v0.5
|-- fpga/     Vivado script that builds the system and the bitstreams
|-- lib/      software library for RTL v0.5 (latest version)
|-- cosim/    co-simulation of the library with the RTL (Verilator)
|-- test/     tests of EcoFlex-HDP, updated for RTL v0.5
|   |-- application/       image, language, and voice recognition
|   |-- micro-benchmark/   HDC operations on the CPU and on the HPU
|-- eval/     evaluation of EcoFlex-HDP+ (see eval/README.md)
    |-- board/     programs and scripts as they were run on the board
    |-- train/     training of the vectors on a PC
    |-- results/   results from the board
    |-- figures/   script and values of the figures
```

`src/` and `test/` have the layout of the original repository. The library files in `test/application/*` and in `eval/board/*` are the versions with which those programs were run on the board. `lib/` holds the latest version.

## Requirements

- Board: PYNQ-Z1 (XC7Z020) with the PYNQ v3.1.1 image
- Vivado 2025.2 for the bitstreams
- [u-dma-buf](https://github.com/ikwzm/udmabuf) kernel module, built on the board
- For the co-simulation on a PC: Verilator (tested with 5.020) and gcc

## Bitstreams

The bitstreams are not in this repository. In the Vivado Tcl Console, run

```
source <path of this repository>/fpga/run_v05.tcl
```

The script builds the system (Zynq PS, AXI DMA, and HPU at 125 MHz) for the following configurations. The results are written to the folder `ecoflex_v05_run/result` next to the repository. Each bitstream `ecoflex_<job>.bit` comes with its `.hwh` file.

| Job | Vector bits | Item memory entries | Counter bits | Bitstream |
|---|---|---|---|---|
| `v05_cw16_m1024` | 1024 | 1024 | 16 | yes |
| `v05_cw26_m1024` | 1024 | 1024 | 26 | yes |
| `v05_cw26_m512` | 1024 | 512 | 26 | yes |
| `v05_cw12_m1024` | 1024 | 1024 | 12 | no (reports only) |
| `v05_d512_cw16_m1024` | 512 | 1024 | 16 | yes |
| `v05_d256_cw16_m1024` | 256 | 1024 | 16 | yes |

The three recognition tasks are run with 26-bit counters, as in EcoFlex-HDP. The CARDIO, EMG, and UCIHAR datasets are run with 16-bit counters.

## Vector length

Compile the current library in `lib/` with `-DHDC_DIM=<bits>` matching the bitstream (`DIM + 1`). It accepts powers of two from 32 to 1024 bits, the range with whole 32-bit transfers and all rotations addressable by one 10-bit operand. The default is 1024. The board packages in `eval/board/` retain the headers and build settings used for the published measurements.

When generating level vectors, `v5_init` flips at least one new bit between successive levels. It requires at most `HDC_DIM + 1` levels, subject to the existing limit of 256.

## Check without the board

`cosim/build_cosim.sh` builds a program that uses the library together with the RTL model of the HPU. The following commands run the self-test of RTL v0.5 with 1024-bit vectors, 1024 entries, and 16-bit counters.

```
bash cosim/build_cosim.sh 1024 10 16 /tmp/selftest eval/board/ecoflex_v05c_board/hpu_selftest_v05.c
/tmp/selftest 1024 16 64
```

The last line of the output is `ALL PASS: 12 of 12 tests passed`.

To run the same self-test against the current library at all six vector lengths, run `bash cosim/test_dimensions.sh`. Pass individual lengths as arguments for a shorter run, e.g. `bash cosim/test_dimensions.sh 32 128`.

## Running on the board

`eval/README.md` describes the scripts that load a bitstream, build the programs on the board, run them, and compare every result of the HPU with a software model. The script `eval/board/ecoflex_v05_board/run_v05.sh` also runs the three recognition tasks in `test/application` with and without the sequencer.

The library reads the registers of the DMA and of the HPU through `/dev/mem` when it is compiled with `-DHDC_DEVMEM`, so no device tree overlay is needed. Without this flag it uses `/dev/uio0` and `/dev/uio1` as in the original repository.

## Reference

We would greatly appreciate it if you could kindly acknowledge our tool in your research by referencing the following publications:
````
@inproceedings{IsakaSIS2024Date,
   title={EcoFlex-HDP: High-Speed and Low-Power and Programmable Hyperdimensional-Computing Platform with CPU Co-processing},
   author={Yuya Isaka and Nau Sakaguchi and Michiko Inoue and Michihiro Shintani},
   booktitle={Proceedings of the Conference on Design, Automation \& Test in Europe (DATE)},
   year={2024}
}
````

A journal paper on EcoFlex-HDP+ is in preparation. Its reference will be added here.
