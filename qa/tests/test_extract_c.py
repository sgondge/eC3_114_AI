"""The C extractor must copy firmware functions verbatim, and the host C harness must catch real regressions (mutation check)."""
import re
import shutil

import pytest

from fwqa.config import load_config
from fwqa.testing.extract_c import ExtractError, extract_for_test

pytestmark = pytest.mark.kind("unit")

CFG = load_config()


def write(tmp_path, directive):
    t = tmp_path / "t.c"
    t.write_text(directive + "\nint main(void){return 0;}\n", encoding="utf-8")
    return t


def test_extracts_function_verbatim_with_its_macros(tmp_path):
    t = write(tmp_path, "// extract: project/AP/Payload.c fnv1a64_le, FNV1A64_SEED")
    out = extract_for_test(CFG, t, tmp_path)
    assert len(out) == 1
    text = out[0].read_text(encoding="utf-8")
    src = (CFG.root / "project/AP/Payload.c").read_text(encoding="utf-8", errors="replace")
    body = re.search(r"static uint64_t fnv1a64_le\(.*?\n\}", src, re.S).group(0)
    assert body.replace("\r", "") in text.replace("\r", "")
    assert "FNV1A64_PRIME" in text and "FNV1A64_SEED" in text


def test_unknown_function_or_file_is_an_error(tmp_path):
    with pytest.raises(ExtractError):
        extract_for_test(CFG, write(tmp_path, "// extract: project/AP/Payload.c no_such_function"), tmp_path)
    with pytest.raises(ExtractError):
        extract_for_test(CFG, write(tmp_path, "// extract: project/AP/nope.c f"), tmp_path)


@pytest.mark.skipif(CFG.find_c_compiler() is None, reason="no host C compiler")
def test_crc_unit_test_detects_a_mutated_polynomial(tmp_path):
    """Mutation check: change the CRC polynomial in the extracted copy; the known-answer test must then fail."""
    from fwqa.testing.backends import run_proc
    t = CFG.qa_dir / "c_unit" / "test_ota_backup_helpers.c"
    extract_for_test(CFG, t, tmp_path)
    h = tmp_path / "extracted_ota_backup.h"
    assert "0x1021u" in h.read_text()
    h.write_text(h.read_text().replace("0x1021u", "0x8005u"), encoding="utf-8")
    exe = tmp_path / "m.exe"
    cc = CFG.find_c_compiler()
    rc, out, _ = run_proc(cc + ["-std=gnu99", "-I", str(tmp_path), "-I", str(CFG.qa_dir / "c_unit"), str(t), "-o", str(exe)], cwd=tmp_path, timeout=120)
    assert rc == 0, out
    rc, out, _ = run_proc([str(exe)], cwd=tmp_path, timeout=60)
    assert rc != 0 and "test_crc16_check_value:FAIL" in out
