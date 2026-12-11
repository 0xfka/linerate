# About the repository

This project aims to parse valid pcapng files and send the packets through given NIC port, using io_uring for NVMe to DRAM, with a future TX backend which hasn't been decided.
The goal is to reach the highest MPPS hardware allows.

The pcapng data used for benchmarks will have packet sizes around 64-80 bytes. Random sizes will prevent overfitting the code, and smaller packet sizes will allow us to have higher MPPS with the same NVMe
bandwith.

Benchmarks run on a self-hosted machine for every PR and push to master, see [docs/benchmarking.md](docs/benchmarking.md).
