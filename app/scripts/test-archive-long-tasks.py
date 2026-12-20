"""Exercise the desktop planner beyond its former fixed task limits.

Run with the bundled Python and -I -B. The model, clock, and client are local
fixtures; no actual window, account, network connection, or keys are used.
"""

import asyncio
import io
import json
import sys
import tempfile
from contextlib import ExitStack
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "src"))

from PIL import Image

from ex_c_use.config import Config
from ex_c_use.decide.fake import FakeDecider
from ex_c_use.providers.fake import FakeProvider
from ex_c_use.server.dispatch import SessionBrain
from ex_c_use.server.session import Session
from ex_c_use.types import Frame


ADVANCE = "click 56 38"
GESTURES = [f"scroll {50 + i} 40 0 480" if i % 2 == 0 else f"drag {60 + i} 75 60 10" for i in range(6)]
COMPLETE = 'done "finished all test pages"'
QUESTION = 'say "Which test page should I open next?"'
WAIT = "wait 1"
TASK = "Advance all pages of the synthetic test wizard."
OPEN_APP = r'open "Fixture \"Quoted\" App"'
OPEN_COMPLETE = 'done "opened the synthetic app"'
OPEN_RECEIPT = r'OS acknowledged the last open command for "Fixture \"Quoted\" App".'
OPEN_TASK = 'Launch the synthetic app named Fixture "Quoted" App.'


class Model(FakeProvider):
    def __init__(self, *, script=None, stop_after=None):
        commands = [ADVANCE] * 11 + [COMPLETE] if script is None else script
        super().__init__(script=[line + "\n" for line in commands])
        self.stop_after = stop_after
        self.waiting = asyncio.Event()
        self.cancelled = False

    async def stream(self, *args, **kwargs):
        if len(self.calls) == self.stop_after:
            self.waiting.set()
            try:
                await asyncio.Future()
            except asyncio.CancelledError:
                self.cancelled = True
                raise
        async for chunk in super().stream(*args, **kwargs):
            yield chunk


class OpenModel(Model):
    def __init__(self, *, with_followup=False):
        script = [OPEN_APP, OPEN_COMPLETE]
        if with_followup:
            # An erroneous early done must be rejected before the next click.
            script += [ADVANCE, COMPLETE]
        super().__init__(script=script)

    async def stream(self, messages, **kwargs):
        if len(self.calls) == 1:
            prompt, context = (message.content for message in messages)
            assert "Before issuing an action, check whether the user's full goal is already met" in prompt
            assert "Once Confirmed commands shows a successful open" in prompt
            assert "If they asked for further work, proceed to the next required step" in prompt
            assert f"{OPEN_APP} (ok)" in context
        async for chunk in super().stream(messages, **kwargs):
            yield chunk


class OpenDecider(FakeDecider):
    def __init__(self, *, with_followup=False):
        super().__init__()
        self.with_followup = with_followup
        self.verified_open = False
        self.checked_extra_work = False

    async def decide(self, questions, *, text="", images=(), state=None):
        if any(question.name == "step_done" for question in questions):
            if "OS acknowledged the last open command" in text:
                assert OPEN_RECEIPT in text
                assert "It does not confirm that any further requested work happened." in text
                if not self.with_followup:
                    self.verified_open = True
                elif "Expected effect: opened the synthetic app" in text:
                    self.checked_extra_work = True
            if self.with_followup:
                complete = images[-1].seq > 1
            else:
                complete = OPEN_RECEIPT in text
            # Accept explicit done, but still let the next planner turn run.
            self.answers["step_done"] = 0.75 if complete else 0.1
        return await super().decide(questions, text=text, images=images, state=state)


class Wire:
    def __init__(self):
        self.errors = []

    async def send(self, data):
        event = json.loads(data)
        if event["type"] == "error":
            self.errors.append(event["data"]["code"])


class Fixture:
    def __init__(self, directory, mode, *, tick=0, progress=True, script=None,
                 stop_after=None, model=None, decider=None, **limits):
        config = Config(provider="openai-compatible:fixture", decider="local:",
                        data_dir=str(directory), log_sessions=False,
                        app_response_timeout_s=0.01, **limits)
        self.wire = Wire()
        self.model = Model(script=script, stop_after=stop_after) if model is None else model
        self.decider = FakeDecider({"step_done": 0.75}) if decider is None else decider
        self.session = Session(config, self.wire)
        self.session.mode = mode
        self.session.modes.add(mode)
        self.session.consent = mode == "drive"
        self.session.request = self.request
        self.tick = tick
        self.progress = progress
        self.elapsed = 0
        self.actions = []
        self.directory = directory

    def __enter__(self):
        loop = asyncio.get_running_loop()
        event_time, session_time = loop.time, self.session.clock.now
        self.stack = ExitStack()
        # Advance both clocks so a test catches either a limit in Brain or
        # an asyncio timeout around the whole task in Session.plan.
        self.stack.enter_context(patch.object(loop, "time", lambda: event_time() + self.elapsed))
        self.stack.enter_context(patch.object(
            self.session.clock, "now", lambda: session_time() + self.elapsed))
        self.stack.enter_context(patch(
            "ex_c_use.safety.acting.lock_path", return_value=self.directory / "acting.lock"))
        self.stack.enter_context(patch(
            "ex_c_use.server.session.get_provider", return_value=self.model))
        # A positive final verdict below the early-completion threshold.
        self.stack.enter_context(patch(
            "ex_c_use.server.session.get_decider", return_value=self.decider))
        self.push_frame()
        return self

    def __exit__(self, *exc):
        self.stack.close()

    def push_frame(self):
        frame = io.BytesIO()
        Image.new("RGB", (128, 96), (100 + len(self.actions) * 5, 130, 150)).save(frame, "JPEG")
        now = self.session.clock.now()
        self.session.ring.push(Frame(frame.getvalue(), 128, 96, now,
            meta={"captured": now, "client_ts": now}))

    async def request(self, command_id, event_type, timeout, **payload):
        assert event_type == "computer.commands", event_type
        command, = payload["cmds"]
        stamp = self.session.clock.now()
        if command["line"] in {ADVANCE, OPEN_APP, *GESTURES}:
            self.actions.append(command["line"])
            self.elapsed += self.tick
            if self.progress and command["line"] != OPEN_APP:
                self.push_frame()
        else:
            assert command["line"] in {COMPLETE, QUESTION, WAIT, OPEN_COMPLETE}, command
        await asyncio.sleep(0)
        return {"ok": True, "at": stamp}

    async def start(self, text=TASK):
        started = await self.session.call("run_task", text=text)
        return started["task_id"]

    async def finish(self):
        async with asyncio.timeout(300):
            await self.session.job

    async def assert_status(self, task_id, outcome, errors):
        result = await self.session.call("task_status", id=task_id)
        assert result["outcome"] == outcome and self.wire.errors == errors, result
        return result


async def main():
    with tempfile.TemporaryDirectory(prefix="cua-long-task.") as scratch:
        directory = Path(scratch)
        for mode, tick in (("background", 0), ("drive", 15)):
            with Fixture(directory, mode, tick=tick) as fixture:
                task_id = await fixture.start()
                await fixture.finish()
                result = await fixture.assert_status(task_id, "completed", [])
                assert "finished all test pages" in result["notes"], result
                assert len(fixture.model.calls) == 12 and len(fixture.actions) == 11
                if tick:
                    assert fixture.elapsed > 120
            print(f"PASS {mode} task reaches turn 12 and completes"
                  + (" after bypassing the former 120-second default" if tick else ""))

        for mode in ("background", "drive"):
            with Fixture(directory, mode, progress=False, stop_after=11) as fixture:
                task_id = await fixture.start()
                async with asyncio.timeout(2):
                    await fixture.model.waiting.wait()
                    state = await fixture.assert_status(task_id, None, [])
                    assert state["state"] == "active", state
                    assert fixture.session.ring.seq == 1
                    assert fixture.actions == [ADVANCE] * 11
                    assert await fixture.session.call("stop") == {"stopped": True}
                assert fixture.model.cancelled and fixture.session.job.cancelled()
                assert fixture.actions == [ADVANCE] * 11
                await fixture.assert_status(task_id, "stopped", [])
            print(f"PASS {mode} sends 11 repeated actions on a fixed frame and waits for explicit Stop")

        for mode in ("background", "drive"):
            for progress in (False, True):
                with Fixture(directory, mode, progress=progress,
                             script=GESTURES + [ADVANCE, COMPLETE]) as fixture:
                    task_id = await fixture.start("Perform the test gestures, then click the test button.")
                    await fixture.finish()
                    await fixture.assert_status(task_id, "completed", [])
                    assert fixture.actions == GESTURES + [ADVANCE], fixture.actions
                    assert len(fixture.model.calls) == len(GESTURES) + 2
                    if not progress:
                        assert "No visible screen change after " + GESTURES[0] in str(fixture.model.calls[1])
            print(f"PASS {mode} sends all six model gestures and the next click on both fixed and changing images")

        with Fixture(directory, "background", progress=False) as fixture:
            task_id = await fixture.start()
            await fixture.finish()
            result = await fixture.assert_status(task_id, "completed", [])
            assert "finished all test pages" in result["notes"], result
            assert fixture.actions == [ADVANCE] * 11 and fixture.session.ring.seq == 1
        print("PASS a standalone done is verified after 11 repeated actions on a fixed frame")

        for with_followup in (False, True):
            model = OpenModel(with_followup=with_followup)
            decider = OpenDecider(with_followup=with_followup)
            with Fixture(directory, "background", model=model, decider=decider) as fixture:
                fixture.session.platform = "macos"
                task = OPEN_TASK + " Then advance its test page." if with_followup else OPEN_TASK
                task_id = await fixture.start(task)
                await fixture.finish()
                result = await fixture.assert_status(task_id, "completed", [])
                if with_followup:
                    assert decider.checked_extra_work and "finished all test pages" in result["notes"], result
                    assert fixture.actions == [OPEN_APP, ADVANCE]
                    assert fixture.session.ring.seq == 2 and len(model.calls) == 4
                else:
                    assert decider.verified_open and "opened the synthetic app" in result["notes"], result
                    assert fixture.actions == [OPEN_APP]
                    assert fixture.session.ring.seq == 1 and len(model.calls) == 2
        print("PASS an acknowledged open completes on an unchanged screen without opening twice")
        print("PASS an acknowledged open does not complete a task with a pending follow-up action")

        with Fixture(directory, "dry-run", progress=False) as fixture:
            task_id = await fixture.start()
            await fixture.finish()
            await fixture.assert_status(task_id, "stopped", ["stuck"])
            assert len(fixture.actions) == 2
        print("PASS Dry-run retains its original repeat guard")

        prose = "I will consider this carefully"
        with Fixture(directory, "background", script=[prose, prose, WAIT, prose, prose, prose]) as fixture:
            task_id = await fixture.start()
            await fixture.finish()
            result = await fixture.assert_status(task_id, "stopped", ["error"])
            assert not fixture.actions and len(fixture.model.calls) == 6
            assert "no valid commands" in result["notes"][-1], result
        print("PASS three consecutive invalid replies stop a task after a valid wait")

        run_turn = SessionBrain._turn

        async def interrupted_turn(brain, turn):
            if turn <= 3:
                brain.interrupt("needs_replan")
            return await run_turn(brain, turn)

        with Fixture(directory, "background", script=[ADVANCE] * 4 + [COMPLETE]) as fixture:
            with patch.object(SessionBrain, "_turn", interrupted_turn):
                task_id = await fixture.start()
                await fixture.finish()
            await fixture.assert_status(task_id, "completed", [])
            assert len(fixture.actions) == 1
        print("PASS replanning before the first command does not count as an invalid reply")

        with Fixture(directory, "background", script=[ADVANCE] * 11 + [QUESTION]) as fixture:
            task_id = await fixture.start()
            await fixture.finish()
            result = await fixture.assert_status(task_id, "needs_input", [])
            assert "Which test page should I open next?" in result["notes"], result
            assert len(fixture.actions) == 11
        print("PASS a planner question pauses for user input after turn 11")

        with Fixture(directory, "background", max_turns=3) as fixture:
            task_id = await fixture.start()
            await fixture.finish()
            await fixture.assert_status(task_id, "stopped", ["max_turns"])
            assert len(fixture.actions) == 3
        with Fixture(directory, "drive", tick=5, max_seconds=2) as fixture:
            task_id = await fixture.start()
            await fixture.finish()
            await fixture.assert_status(task_id, "stopped", ["timeout"])
            assert len(fixture.actions) == 1
        print("PASS explicitly configured turn and time budgets still apply")

        defaults = Config()
        for mode, turns in (("guide", 6), ("dry-run", 6)):
            assert defaults.turns_for(mode, desktop=True) == turns
            assert defaults.seconds_for(mode, desktop=True) == 120
        assert defaults.turns_for("drive") == 10
        assert defaults.seconds_for("drive") == 120
        explicit_default = Config(named=frozenset({"max_seconds"}))
        assert explicit_default.seconds_for("background", desktop=True) == 120
        print("PASS Guide, Dry-run and CLI retain their existing default budgets")


if __name__ == "__main__":
    asyncio.run(main())
