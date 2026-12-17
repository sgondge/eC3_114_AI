"""pytest configuration for the fwqa suites: custom markers used by discovery and risk/coverage mapping."""


def pytest_configure(config):
    config.addinivalue_line("markers", "covers(*refs): what the test exercises: 'RISK-07', 'RISK-07/T1', 'fsm:ui', 'src:project/AP/FSM.c', 'bug:12'")
    config.addinivalue_line("markers", "kind(name): functional | negative | stress | regression | fault | model | static | unit")
