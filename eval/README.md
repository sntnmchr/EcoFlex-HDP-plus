# Evaluation of EcoFlex-HDP+

This folder holds the programs, scripts, and results of the evaluation with RTL v0.5 on the PYNQ-Z1 board.

| Measurement | Script | Result file in `results/` | Values of the figure in `figures/data/` |
|---|---|---|---|
| Three recognition tasks (image, voice, language) with the control signals from the CPU and with the sequencer | `board/ecoflex_v05_board/run_v05.sh` | `v05_tasks.csv` | `seq_time.csv` |
| Encoding in three cases: method of EcoFlex-HDP, sequencer with one sample per transfer, sequencer with 4096 samples per transfer | `board/ecoflex_cmp14_board/run_cmp14.sh` | `cmp14.csv` | `encoding_ways.csv` |
| Time for each sample of encoding, learning, and inference with 1024, 512, and 256 bits | `board/ecoflex_v05b_board/run_v05b.sh` | `v05b_bench.csv` | `sample_time.csv` |
| Trained vectors on the board | `board/ecoflex_v05c_board/run_v05c.sh` | `v05c_bench.csv` | |
| Accuracy with random and trained vectors (software model) | `train/acc_study.c`, `train/run_ldc.py` | | `accuracy.csv`, `largest_class.csv`, `emg_subjects.csv` |
| FPGA resources | `../fpga/run_v05.tcl` | | `resources.csv` |
| Power of the board, read on a USB power meter | `board/ecoflex_power_board/run_power.sh` | `power_readings.tsv`, `power_log.txt` | `power.csv`, `energy_tasks.csv`, `energy_datasets.csv` |

The `*_summary.txt` files in `results/` are the summaries that the scripts wrote on the board. Times in the figures are medians of five repetitions.

## Board programs (`board/`)

The five folders are the packages as they were run on the board. Each folder holds the version of the library and of `hdc_bench.c` with which it was run, so the same file can differ between the folders. `../lib` holds the latest version of the library.

To run a package:

1. Copy the five folders to the board and keep them next to each other, because the later scripts look for the bitstreams of the earlier ones.
2. Put the bitstreams and their `.hwh` files into the folders:
   - `ecoflex_v05_board/`: `ecoflex_v05_cw16_m1024`, `ecoflex_v05_cw26_m1024`, `ecoflex_v05_cw26_m512`
   - `ecoflex_v05b_board/`: `ecoflex_v05_d512_cw16_m1024`, `ecoflex_v05_d256_cw16_m1024`
3. Make the dataset files (see below) and copy `data_cardio.bin`, `data_emg.bin`, and `data_ucihar.bin` into each of the five folders. Without these files, `run_v05.sh` and `run_v05b.sh` use synthetic data of the same shapes.
4. Build `u-dma-buf.ko` on the board and put the folder `udmabuf-master` next to the four folders, or set `KO` to the path of the module.
5. As root, in the PYNQ environment, run the script of the folder, for example `bash run_v05b.sh`.

Each script loads the bitstreams one after another with the PYNQ `Overlay` class, loads u-dma-buf, compiles the programs on the board, runs the self-tests and the measurements, compares every result of the HPU with the software model in `hdc_v05.h`, and writes `*_results.tgz` into its folder.

Settings through environment variables:

| Variable | Meaning | Default |
|---|---|---|
| `REPS` | repetitions of each measurement | 5 |
| `KO` | path of `u-dma-buf.ko` | `../udmabuf-master/u-dma-buf.ko` |
| `REPO` | path of this repository, for the three recognition tasks in `run_v05.sh` (their data are in `test/application`) | a folder named `EcoFlex-HDP*` next to the package |
| `FLAGS` | compiler flags; `-DHDC_STUB` runs the scripts on a PC without the HPU, with the software model only | `-DHDC_DEVMEM` |

## Datasets

The dataset files are not in this repository. `board/ecoflex_v05_board/make_data.py` makes them from the public files:

- UCIHAR: Human Activity Recognition Using Smartphones, UCI Machine Learning Repository (id 240), the files `X_train.txt`, `y_train.txt`, `X_test.txt`, and `y_test.txt`
- CARDIO: Cardiotocography, UCI Machine Learning Repository (id 193), the raw data sheet of `CTG.xls` saved as CSV
- EMG: `dataset.mat` of https://github.com/abbas-rahimi/HDC-EMG

```
python3 board/ecoflex_v05_board/make_data.py --ucihar <folder> --ctg <file.csv> --out data
python3 board/ecoflex_v05_board/make_data.py --emg <dataset.mat> --emg-subjects 1 --out data
for k in 1 2 3 4 5; do python3 board/ecoflex_v05_board/make_data.py --emg <dataset.mat> --emg-subjects $k --suffix _s$k --out data; done
```

The EMG dataset holds the recordings of five subjects. The times for EMG were measured on the board with the file of the first subject, `data_emg.bin`. The accuracy for EMG is the mean over the five subjects, with class vectors learned for each subject. The files `data_emg_s1.bin` to `data_emg_s5.bin` hold one subject each (54757 train samples and 164307 test samples in total), and `data_emg_s1.bin` is the same file as `data_emg.bin`. The script prints the sizes of the files and the first digits of their SHA-256 values. The files of the evaluation have the following values.

| File | Train samples | Test samples | SHA-256 |
|---|---|---|---|
| `data_cardio.bin` | 1701 | 425 | `6cf24cbc97d2b6b5048a77041a1ffc0a72234302eb71ebfde6919bfa6c349152` |
| `data_emg.bin` | 12388 | 37169 | `9a733039b4fc4a82960178d6b92678fab16b063479c668848fb9863ccd4c95b9` |
| `data_ucihar.bin` | 7352 | 2947 | `e33390f2756c3e0d6b825149fa4bec4b79e783512df3d51106e0775b081a730f` |

## Accuracy with random vectors (`train/acc_study.c`)

`acc_study.c` computes the accuracy with random vectors in the internal memory, with the software model in `hdc_v05.h`:

```
gcc -O2 -DHDC_DIM=1024 -I../lib -o acc_study train/acc_study.c
./acc_study data/data_emg_s1.bin 20261212 0 0
```

The arguments are the data file, the seed of the vectors, the number of epochs of retraining, and the seed of the order of the samples. The first line that starts with `epoch` gives the accuracy after the class vectors are learned once: the seventh field is the accuracy on the train data, and the eighth field is the accuracy on the test data. The seeds of the figure are 20261212, 1, 2, 3, and 4. `figures/data/emg_subjects.csv` lists the accuracy for each subject of EMG, and the EMG rows of `accuracy.csv` are the means over the five subjects.

## Training of the vectors (`train/`)

`ldc_train.py` trains the feature vectors, the level vectors, and the class vectors together on a PC (NumPy and SciPy). `run_ldc.py` runs one job for each vector length and seed and writes the item memory image (`im_*.bin`) and the class vectors (`cv_*.bin`) that `hdc_bench` loads into the HPU. The dataset files are read from `eval/data`, or from the folder in `HDC_DATA`.

```
python3 train/run_ldc.py <output folder> ucihar 12  256,512,1024 0,1,2,3,4 2
python3 train/run_ldc.py <output folder> cardio 150 256,512,1024 0,1,2,3,4 2
```

The arguments are the output folder, the dataset, the number of epochs, the vector lengths, the seeds, and the number of processes. `ldc_check.c` computes the accuracy of the trained vectors with the software model in `hdc_v05.h`:

```
gcc -O2 -DHDC_DIM=1024 -I../lib -o ldc_check train/ldc_check.c
./ldc_check data/data_ucihar.bin <im file> <cv file>
```

The files `im_*.bin` and `cv_*.bin` in `board/ecoflex_v05c_board` are the vectors of seed 0 that were run on the board.

## Power of the board (`board/ecoflex_power_board/`)

The power is that of the whole board. A USB power meter (FNIRSI FNB58) is connected between a 5 V USB supply and the micro-USB port of the board, and the board takes its power from this port (jumper JP5 at USB). `run_power.sh` puts the board into one state after another, waits, and asks for the reading of the meter. The load keeps running until the reading is typed, as watts or as volts and amperes. Each state was read once, 15 s or more after its start.

```
bash run_power.sh
```

The script uses the bitstreams in `ecoflex_v05_board/` and `ecoflex_v05b_board/` and needs the three dataset files and, for the three recognition tasks, this repository on the board (`REPO`). It has 22 states:

- Bitstream with 26-bit counters: idle, and the image, voice, and language tasks, each with the control signals from the CPU (`legacy`) and with the sequencer (`seq`). With `HDC_HOLD` in the environment, a task program reads its first data file once and repeats the execution for that file (`hdc_hold.h`), so that no file is read while the meter is read. Every result is compared with the result of the earlier runs on the board (`ref_result_*.bin`).
- Bitstreams with 16-bit counters for 1024, 512, and 256 bits: idle, the encoding of UCIHAR by software on the CPU (`sw ucihar`), and the learning and the inference on the HPU, repeated, for CARDIO, EMG, and UCIHAR (`hw <dataset>`, `hdc_power.c`).

`SETTLE` is the time in seconds before the script asks for the reading (default 10), and `SKIP_TASKS=1` leaves out the bitstream with 26-bit counters. The script writes `power_results.tgz`, which holds `power_readings.tsv` (one line for each state: bitstream, state, reading, seconds before the reading, and the line that the load printed) and `power_log.txt`.

The files in `figures/data/` hold the readings and the energy values that follow from them:

| File | Content |
|---|---|
| `power.csv` | the reading in watts for each of the 22 states |
| `energy_tasks.csv` | energy of the learning of the three recognition tasks: `energy_j` = `power_w` x `exec_s`, where `exec_s` is the execution time in `seq_time.csv`. `hold_s` is the time of one repetition during the power run, and `differ` is the number of results that differed from the earlier results (0) |
| `energy_datasets.csv` | energy for one sample of the learning and of the inference: `energy_uj` = `power_w` x `time_fig_us`, where `time_fig_us` is the time in `sample_time.csv`. `time_run_us` is the time for one sample during the power run, `energy_run_uj` is the energy with that time, and `time_diff_pct` is the difference between the two times |

The energy of the encoding of UCIHAR by software is the reading of the state `sw ucihar` times the time for one sample that the load printed (`us=` in `power_readings.tsv`).

## Figures (`figures/`)

```
python3 figures/plot_results.py
```

The script reads `figures/data/*.csv` and writes six PDF files to `figures/out`. It needs Matplotlib and pandas and uses the Liberation Sans font.
