import sys

from fwqa.config import Config


def test_find_tool_in_qa_local_cmake_install(tmp_path, monkeypatch):
    monkeypatch.delenv("FWQA_CTEST", raising=False)
    monkeypatch.setenv("PATH", "")
    executable = "ctest.exe" if sys.platform == "win32" else "ctest"
    tool = tmp_path / ".tools" / "cmake" / "data" / "bin" / executable
    tool.parent.mkdir(parents=True)
    tool.write_text("")
    cfg = Config(raw={}, qa_dir=tmp_path, root=tmp_path)

    assert cfg.find_tool("ctest") == str(tool)
