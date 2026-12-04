# BLAST: Fast File Transfer over UDP

A C implementation of **BLAST**, a bulk file-transfer protocol built on UDP sockets, written for CSc 412: Computer Networks (CCNY, Fall 2026).

BLAST does not acknowledge every packet the way TCP does. The sender transmits a file as large *blasts* of records at full speed, then asks once per blast which records are missing and resends only those. A built-in *garbler* drops packets at a chosen rate, so the protocol can be tested, and its throughput measured, under controlled packet loss.

**Results at a glance:** 185 of 185 transfers of a 12 MB file arrived byte-identical at loss rates of 0–30 %, with loss applied to every packet type in both directions. No record was ever received twice.

![Throughput vs. packet loss](figures/throughput_vs_loss.png)

## How the protocol works

| Phase | Exchange |
|---|---|
| 1. Setup | `FILE_HDR` (file size, record size 256/512/1024, blast size M, file name) → `FILE_HDR_ACK` (agreed values) |
| 2. Data | For each blast of up to M records: `DATA` packets → `IS_BLAST_OVER(Mst, Mfin)` → `REC_MISS` (missing ranges) → resend only those, until `REC_MISS` is empty |
| 3. Close | `DISCONNECT` → `DISCONNECT_ACK`; the receiver lingers for 3 s to answer late retransmissions |

- **DATA packets** carry up to 16 records as a list of segments `{(st₁,end₁), …, (stₙ,endₙ)}` followed by the record bytes. Retransmissions can therefore pack records that are not consecutive into one packet.
- **Every request has a timer.** `FILE_HDR` is retried after 1 s, and `IS_BLAST_OVER` and `DISCONNECT` after 300 ms. Queries carry a sequence number, so a late `REC_MISS` is ignored.
- **The receiver** writes each record straight to its file offset with `pwrite()` and tracks arrivals in a per-record bitmap, so records can arrive in any order.

<p align="center">
  <img src="figures/sequence.png" width="48%" alt="Message flow">
  <img src="figures/sender_fsm.png" width="48%" alt="Sender state machine">
</p>

## Repository layout

| Path | Contents |
|---|---|
| `blast.h` | Packet types and packed packet structures shared by both programs |
| `garble.h` | The garbler: `g_sendto()` drops each outgoing packet with probability *p* |
| `sender.c` | File sender: setup, packet builder, blast loop, loss recovery, disconnect, statistics |
| `receiver.c` | File receiver: IDLE/ACTIVE/LINGER state machine, record bitmap, `REC_MISS` generation |
| `run_experiments.sh` | Runs transfers at several loss rates, checks each file with `cmp`, writes `results.csv` |
| `plot.py` | Draws the baseline throughput-vs-loss graph from `results.csv` |
| `results.csv`, `rx_*.log` | Baseline measurements (8 loss rates × 5 runs) and receiver logs |
| `experiments/run_tuning.sh` | Re-runs the timeout, blast-size and record-size experiments |
| `experiments/analyze.py` | Summarises all CSVs, compares them with an analytical model, draws the charts |
| `experiments/diagrams.py` | Draws the protocol diagrams |
| `experiments/data/` | Tuning data: `T_*` (timeout), `M_*` (blast size), `RS_*` (record size), `SWEEP_*` (full loss sweeps at 50 and 300 ms) |
| `figures/` | All charts and diagrams |

## Build and run

```bash
gcc -O2 -Wall -o sender   sender.c
gcc -O2 -Wall -o receiver receiver.c
```

```bash
# terminal 1: receiver on UDP port 9500, accepts M up to 10000, drops 5 % of the packets it sends
./receiver 9500 10000 0.05

# terminal 2: send a file with 512-byte records, M = 1000, and 5 % loss on the sender side
./sender 127.0.0.1 9500 myfile.bin 512 1000 0.05
cmp myfile.bin recv_myfile.bin && echo identical
```

Usage: `./sender <ip> <port> <file> <record_size> <M> [loss_rate]` and `./receiver <port> <max_M> [loss_rate]`. The receiver stores the file as `recv_<name>` and keeps running, ready for the next transfer. To transfer between two machines, start the receiver on one and pass its IP address to the sender.

## Reproducing the experiments

```bash
head -c 12000021 /dev/urandom > test12mb.bin          # 12 MB test file (ignored by git)

./run_experiments.sh test12mb.bin 512 1000 5          # baseline: 8 loss rates x 5 runs -> results.csv
python3 plot.py                                       # -> throughput_vs_loss.png

./experiments/run_tuning.sh test12mb.bin              # tuning runs -> experiments/data/ (about 15 min)
python3 experiments/analyze.py                        # summary + charts -> figures/
```

The plotting scripts need `matplotlib` (`pip3 install matplotlib`).

## Results

All measurements were made over loopback on an Apple M2 Pro, with a 12 000 021-byte file, 5 runs per configuration.

**Throughput vs. loss** (512-byte records, M = 1000):

| Loss | 0 % | 1 % | 2 % | 5 % | 10 % | 15 % | 20 % | 30 % |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Mbit/s, 300 ms timer | 4848 | 3094 | 1119 | 108 | 29.4 | 10.4 | 6.98 | 2.82 |
| Mbit/s, 50 ms timer  | 6580 | 3519 | 956 | 249 | 119 | 65.6 | 40.9 | 16.4 |

**What limits throughput is timeouts, not lost data.** Resending thousands of lost records takes milliseconds, but each lost `IS_BLAST_OVER` or `REC_MISS` costs a full timeout. A simple model assuming independent loss predicts the measured timeouts and transfer times (usually within about 20 %), and it points to the two settings that matter most:

![Tuning experiments](figures/tuning.png)

| At 10 % loss | Setting | Mean Mbit/s |
|---|---|---:|
| Retransmission timeout | 1000 → 300 → 100 → 50 ms | 6.9 → 21 → 82 → 179 |
| Blast size M | 200 → 1000 → 10 000 records | 6.4 → 23 → 121 |
| Record size | 256 → 512 → 1024 bytes | 11 → 23 → 40 |

With no loss, control traffic is 52 packets (about 950 bytes) for the whole 12 MB file. TCP with delayed ACKs would need roughly 4 100 ACKs.

## Notes and limitations

- macOS limits UDP datagrams to 9216 bytes by default, so a DATA packet carries at most 8192 bytes of records: 16 records of 256 or 512 bytes, or 8 records of 1024 bytes.
- All results are from loopback. On a real network the link speed caps peak throughput, and loss is often bursty rather than independent.
- The timeout is fixed and there is no congestion control. The receiver serves one transfer at a time and has no idle timeout while a transfer is active.
