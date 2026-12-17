"""Rule fixtures: every rule must fire on the defect AND stay silent on the corrected code (precision matters as much as recall)."""
import pytest

pytestmark = pytest.mark.kind("unit")


def ids(findings):
    return {f.rule_id for f in findings}


def test_wdt001_flags_watchdog_fed_from_isr(analyse):
    f = analyse({"a.c": """
        void WDT_Restart(void);
        void BFTM0_IRQHandler(void) { WDT_Restart(); }
        int main(void) { for (;;) { } }
    """}, only={"WDT001"})
    assert ids(f) == {"WDT001"} and f[0].function == "BFTM0_IRQHandler" and f[0].line == 2


def test_wdt001_silent_when_fed_from_main_loop(analyse):
    f = analyse({"a.c": """
        void WDT_Restart(void);
        void BFTM0_IRQHandler(void) { }
        int main(void) { for (;;) { WDT_Restart(); } }
    """}, only={"WDT001"})
    assert f == []


def test_wdt001_follows_call_chain(analyse):
    f = analyse({"a.c": """
        void WDT_Restart(void);
        static void helper(void) { WDT_Restart(); }
        void TIM_IRQHandler(void) { helper(); }
        int main(void) { for (;;) { } }
    """}, only={"WDT001"})
    assert ids(f) == {"WDT001"}


def test_mem001_unbounded_sprintf(analyse):
    bad = analyse({"a.c": """
        #include <stdio.h>
        void f(const char *s) { char b[8]; sprintf(b, "%s", s); }
    """}, only={"MEM001"})
    good = analyse({"a.c": """
        #include <stdio.h>
        void f(const char *s) { char b[8]; snprintf(b, sizeof b, "%s", s); }
    """}, only={"MEM001"})
    assert ids(bad) == {"MEM001"} and good == []


def test_isr002_flash_write_from_isr(analyse):
    f = analyse({"a.c": """
        void FLASH_ErasePage(unsigned a);
        static void closeSession(void) { FLASH_ErasePage(0x1000); }
        void BFTM1_IRQHandler(void) { closeSession(); }
        int main(void) { for (;;) { } }
    """}, only={"ISR002"})
    assert ids(f) == {"ISR002"}


def test_isr001_blocking_call_in_isr(analyse):
    f = analyse({"a.c": """
        void delay(int ms);
        void SysTick_Handler(void) { delay(5); }
        int main(void) { for (;;) { } }
    """}, only={"ISR001"})
    assert ids(f) == {"ISR001"}


def test_loop001_unbounded_hardware_wait_vs_bounded(analyse):
    bad = analyse({"a.c": """
        volatile int ready;
        void wait(void) { while (!ready) { } }
    """}, only={"LOOP001"})
    good = analyse({"a.c": """
        volatile int ready;
        int wait(void) { int n = 100000; while (!ready && n--) { } return ready; }
    """}, only={"LOOP001"})
    assert ids(bad) == {"LOOP001"} and good == []


def test_stack001_large_local_array(analyse):
    bad = analyse({"a.c": "void f(void) { char big[1024]; big[0] = 1; }\n"}, only={"STACK001"})
    good = analyse({"a.c": "void f(void) { char small[16]; small[0] = 1; }\n"}, only={"STACK001"})
    assert ids(bad) == {"STACK001"} and good == []


def test_arith001_constant_overflow(analyse):
    bad = analyse({"a.c": "long f(void) { return 60 * 60 * 24 * 365 * 100; }\n"}, only={"ARITH001"})
    good = analyse({"a.c": "unsigned long f(void) { return 60UL * 60UL * 24UL * 365UL * 100UL; }\n"}, only={"ARITH001"})
    assert ids(bad) == {"ARITH001"} and good == []


def test_arith003_assignment_in_condition(analyse):
    f = analyse({"a.c": "int g(void); int f(void) { int a; if (a = g()) { return 1; } return 0; }\n"}, only={"ARITH003"})
    assert ids(f) == {"ARITH003"}


def test_recur001_mutual_recursion(analyse):
    f = analyse({"a.c": "void b(int); void a(int n) { if (n) b(n - 1); } void b(int n) { if (n) a(n - 1); }\n"}, only={"RECUR001"})
    assert ids(f) == {"RECUR001"}


def test_inline_suppression(analyse):
    f = analyse({"a.c": """
        #include <stdio.h>
        void f(const char *s) { char b[8]; sprintf(b, "%s", s); /* fwqa-ignore: MEM001 */ }
    """}, only={"MEM001"})
    assert f == []


def test_comments_and_strings_never_trigger_rules(analyse):
    f = analyse({"a.c": """
        void f(void) {
            const char *s = "sprintf(b, x); WDT_Restart(); while(1){}";
            /* sprintf(b, x); */
            // strcpy(a, b);
            (void)s;
        }
    """}, only={"MEM001", "LOOP001", "WDT001"})
    assert f == []


def test_fingerprint_is_stable_when_code_moves(analyse, tmp_path):
    src = """
        #include <stdio.h>
        void f(const char *s) { char b[8]; sprintf(b, "%s", s); }
    """
    a = analyse({"a.c": src}, only={"MEM001"})
    b = analyse({"a.c": "\n\n\n// unrelated edit moves everything down\n" + src}, only={"MEM001"})
    assert a and b and a[0].line != b[0].line and a[0].fingerprint == b[0].fingerprint


def test_fingerprint_changes_when_defect_changes(analyse):
    a = analyse({"a.c": 'void f(const char *s) { char b[8]; sprintf(b, "%s", s); }\n'}, only={"MEM001"})
    b = analyse({"a.c": 'void f(const char *s) { char b[8]; strcpy(b, s); }\n'}, only={"MEM001"})
    assert a[0].fingerprint != b[0].fingerprint


def test_every_finding_carries_the_reporting_fields(analyse):
    f = analyse({"a.c": 'void f(const char *s) { char b[8]; sprintf(b, "%s", s); }\n'})
    assert f
    for x in f:
        assert x.severity in {"INFO", "LOW", "MEDIUM", "HIGH", "CRITICAL"}
        assert x.file and x.line > 0 and x.root_cause and x.risk_impact and x.recommendation and x.fingerprint
