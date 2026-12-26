# Reproducible Linux environment for the whole fwqa toolchain, including the 32-bit host simulator.
#   docker build -f qa/ci/Dockerfile -t fwqa .
#   docker run --rm -v "$PWD":/work -w /work/qa fwqa python -m fwqa run
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive PIP_BREAK_SYSTEM_PACKAGES=1
RUN apt-get update && apt-get install -y --no-install-recommends \
        python3 python3-pip git bash gcc gcc-multilib make qemu-user cmake cppcheck clang-tidy lcov \
    && rm -rf /var/lib/apt/lists/*
RUN pip3 install --no-cache-dir pytest
# qemu-user lets the simulator map flash at address 0 even where vm.mmap_min_addr forbids it (containers usually do)
ENV PYTHONDONTWRITEBYTECODE=1
WORKDIR /work/qa
CMD ["python3", "-m", "fwqa", "run"]
