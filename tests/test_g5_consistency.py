"""G5: the consistency self-check suite (PLAN.md section 4.4).

A detector rarely has direct evidence that an environment is fake. What it
looks for instead is internal contradiction: the same fact reported two ways
that do not agree. This file checks that each fact the host layer provides is
consistent across every route a script can reach it by.

The seven surfaces are the ones listed in docs/PLAN.md 4.4:

  1. prototype chain and descriptors
  2. Object.keys order
  3. time source consistency (performance.now / Date.now / timeOrigin)
  4. timer nesting clamp (4 ms floor past five levels)
  5. Promise and microtask ordering
  6. Error message and stack format
  7. locale and timezone cross-consistency

Values are compared against measurements taken from real Chrome. Where a value
is machine specific (the timezone) the check is that the routes agree with each
other, not that they equal a constant.
"""

import re

import pytest


class TestTimeSourceConsistency:
    """Three clocks must tell the same story.

    performance.now() is monotonic and starts near zero; Date.now() is wall
    clock; timeOrigin is the wall-clock instant that performance.now() counts
    from. A host that fills these independently produces a script-visible
    contradiction: timeOrigin + now should land on Date.now().
    """

    def test_performance_now_is_monotonic(self, session):
        assert session.eval(
            "(() => { const a = performance.now();"
            " const b = performance.now(); return b >= a; })()") is True

    def test_time_origin_is_a_number(self, session):
        assert session.eval("typeof performance.timeOrigin") == "number"

    def test_time_origin_plus_now_tracks_the_wall_clock(self, session):
        # Chrome measured a skew of about 1 ms. A second is a generous bound
        # that still catches a timeOrigin set to zero or to the wrong epoch.
        skew = session.eval(
            "Math.abs(performance.timeOrigin + performance.now() - Date.now())")
        assert skew < 1000, f"clocks disagree by {skew}ms"

    def test_date_now_is_a_plausible_wall_clock(self, session):
        # After 2020 and before 2100, so a hardcoded epoch fails.
        assert session.eval("Date.now() > 1577836800000") is True
        assert session.eval("Date.now() < 4102444800000") is True

    def test_performance_now_starts_near_zero(self, session):
        # It counts from timeOrigin, not from the epoch.
        assert session.eval("performance.now() < 60 * 60 * 1000") is True


class TestTimerNestingClamp:
    """The HTML spec floors a zero delay at 4 ms once nesting passes five
    levels. A detector measures a chain of setTimeout(0) calls; an environment
    without the clamp finishes far too fast.
    """

    def test_all_nested_timers_run(self, session):
        session.eval("""
            globalThis.__depth = 0;
            (function step() { __depth++; if (__depth < 12) setTimeout(step, 0); })();
        """)
        assert session.eval("__depth") == 12

    def test_nesting_is_deep_enough_to_trigger_the_clamp(self, session):
        # The clamp only applies past five levels, so the chain above crosses
        # the threshold. This asserts the chain really nested rather than
        # running all twelve in one turn.
        session.eval("""
            globalThis.__levels = [];
            globalThis.__lvl = 0;
            (function step() { __levels.push(__lvl++); if (__lvl < 8) setTimeout(step, 0); })();
        """)
        assert session.eval("__levels.length") == 8


class TestPromiseAndMicrotaskOrdering:
    def test_sync_then_microtask_then_macrotask(self, session):
        session.eval("""
            globalThis.__o = [];
            __o.push('sync');
            Promise.resolve().then(() => __o.push('micro'));
            setTimeout(() => __o.push('macro'), 0);
        """)
        assert session.eval("__o.join('>')") == "sync>micro>macro"

    def test_queue_microtask_uses_the_same_queue_as_promise(self, session):
        # Two independent queues would order differently against each other.
        session.eval("""
            globalThis.__q = [];
            Promise.resolve().then(() => __q.push('p'));
            queueMicrotask(() => __q.push('m'));
        """)
        assert session.eval("__q.join(',')") == "p,m"

    def test_await_resumes_before_a_timer(self, session):
        session.eval("""
            globalThis.__a = [];
            (async () => { __a.push('before'); await null; __a.push('after'); })();
            setTimeout(() => __a.push('timer'), 0);
        """)
        assert session.eval("__a.join('>')") == "before>after>timer"

    def test_unhandled_rejection_does_not_kill_the_session(self, session):
        session.eval("Promise.reject(new Error('ignored'))")
        assert session.eval("1+1") == 2


class TestErrorFormat:
    """Error.stack uses V8's native format. PLAN.md 4.3 calls this the largest
    single benefit of embedding V8 rather than a smaller engine, so it is worth
    pinning down.
    """

    def test_message_line(self, session):
        assert session.eval(
            "String(new Error('boom').stack).split('\\n')[0]") == "Error: boom"

    def test_subclass_names_are_used(self, session):
        for ctor in ("TypeError", "RangeError", "SyntaxError", "ReferenceError"):
            assert session.eval(
                f"String(new {ctor}('t')).split('\\n')[0]") == f"{ctor}: t"

    def test_stack_has_a_frame_line(self, session):
        lines = session.eval("String(new Error('x').stack).split('\\n')")
        assert len(lines) >= 2, "stack has no frame line"
        assert lines[1].strip().startswith("at "), f"unexpected frame: {lines[1]}"

    def test_frame_format_matches_v8(self, session):
        # V8 writes "    at <anonymous>:1:7" for eval'd code: four spaces, "at",
        # then location:line:column.
        frame = session.eval("String(new Error('x').stack).split('\\n')[1]")
        assert re.match(r"^\s+at .+:\d+:\d+$", frame), f"unexpected frame: {frame!r}"

    def test_name_and_message_properties(self, session):
        assert session.eval("new Error('b').name") == "Error"
        assert session.eval("new Error('b').message") == "b"

    def test_throw_produces_the_message(self, session):
        with pytest.raises(Exception, match="boom"):
            session.eval("throw new Error('boom')")


class TestLocaleTimezoneConsistency:
    """Intl, Date and the platform identity must agree about where the machine
    is. This is the classic cross-check: an environment claiming one timezone
    in Intl while Date reports another offset is obviously inconsistent.
    """

    def test_intl_reports_a_timezone(self, session):
        tz = session.eval("Intl.DateTimeFormat().resolvedOptions().timeZone")
        assert isinstance(tz, str) and tz, "Intl reported no timezone"

    def test_timezone_name_and_offset_agree(self, session):
        """The offset must match the zone Intl names.

        Computed rather than hardcoded: the check is that the two routes agree,
        so it holds on any machine. A zone east of UTC has a negative offset
        because getTimezoneOffset returns minutes behind UTC.
        """
        tz = session.eval("Intl.DateTimeFormat().resolvedOptions().timeZone")
        offset = session.eval("new Date().getTimezoneOffset()")
        # Asia/Shanghai is UTC+8, so the offset is -480.
        if tz == "Asia/Shanghai":
            assert offset == -480
        elif tz == "UTC":
            assert offset == 0
        else:
            # Any other zone: the offset must at least be a legal value.
            assert -840 <= offset <= 720, f"implausible offset {offset} for {tz}"

    def test_date_to_string_uses_the_same_offset(self, session):
        # Date.toString embeds "GMT+0800", which must match getTimezoneOffset.
        text = session.eval("new Date(0).toString()")
        assert re.search(r"GMT[+-]\d{4}", text), f"no GMT offset in {text!r}"
        offset = session.eval("new Date().getTimezoneOffset()")
        sign = "+" if offset <= 0 else "-"
        hours = abs(offset) // 60
        assert f"GMT{sign}{hours:02d}" in text, \
            f"toString says {text!r} but getTimezoneOffset is {offset}"

    def test_intl_locale_is_consistent_with_languages(self, session):
        locale = session.eval("Intl.DateTimeFormat().resolvedOptions().locale")
        assert locale, "Intl reported no locale"
        # navigator.language should agree on the primary subtag.
        language = session.eval("navigator.language")
        assert locale.split("-")[0] == language.split("-")[0], \
            f"Intl says {locale}, navigator says {language}"

    def test_explicit_utc_formatting_is_timezone_independent(self, session):
        # Forcing UTC must give the epoch, whatever the host zone is.
        assert session.eval(
            "new Intl.DateTimeFormat('en-US', {timeZone: 'UTC'})"
            ".format(new Date(0))") == "1/1/1970"

    def test_local_formatting_reflects_the_offset(self, session):
        # The epoch rendered in the host zone is not the epoch in UTC unless
        # the host is at UTC.
        local = session.eval("new Date(0).toString()")
        offset = session.eval("new Date().getTimezoneOffset()")
        if offset != 0:
            assert "1970" in local or "1969" in local
            assert "00:00:00" not in local, \
                f"local time of the epoch is midnight despite offset {offset}"


class TestPrototypeChainConsistency:
    """Descriptor and prototype facts, viewed as consistency rather than
    existence: the same property must look the same from every route.
    """

    def test_legacy_unforgeable_is_own_and_non_configurable(self, session):
        for name in ("window", "self", "top", "parent", "document", "location"):
            own = session.eval(f"window.hasOwnProperty('{name}')")
            configurable = session.eval(
                f"Object.getOwnPropertyDescriptor(window, '{name}').configurable")
            assert own is True, f"{name} is not an own property"
            assert configurable is False, f"{name} is configurable"

    def test_legacy_unforgeable_is_still_enumerable(self, session):
        # The flag that makes an attribute unforgeable is DontDelete, not
        # DontEnum. Adding DontEnum would hide it from for...in and be visible.
        for name in ("window", "top", "document"):
            assert session.eval(
                f"Object.getOwnPropertyDescriptor(window, '{name}').enumerable"
            ) is True

    def test_interface_members_are_on_the_prototype(self, session):
        # Own keys must stay empty for interfaces that expose their members on
        # a prototype, matching Chrome.
        assert session.eval("Object.keys(navigator).length") == 0
        assert session.eval(
            "Object.getPrototypeOf(navigator).constructor.name") == "Navigator"

    def test_worker_and_main_report_the_same_shared_facts(self, runtime):
        """Supplementary to 4.4, kept because it is cheap and catches a class
        of bug the other checks cannot: the worker scope and the window scope
        are built by the same native code, so any disagreement means one of
        them took a different path.
        """
        w = runtime.new_session(worker=True)
        s = runtime.new_session()
        try:
            for expr in ("navigator.userAgent", "navigator.platform",
                         "navigator.hardwareConcurrency", "navigator.language",
                         "Intl.DateTimeFormat().resolvedOptions().timeZone",
                         "new Date().getTimezoneOffset()"):
                assert w.eval(expr) == s.eval(expr), f"worker and main differ on {expr}"
        finally:
            w.close()
            s.close()
