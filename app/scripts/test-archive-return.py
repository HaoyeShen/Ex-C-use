"""Run with the bundled Python -I -B. No desktop input or network calls."""

import asyncio

from ex_c_use.commands import parse_line
from ex_c_use.config import Config
from ex_c_use.decide.fake import FakeDecider
from ex_c_use.safety.gate import TypedLine
from ex_c_use.server.dispatch import WireGate


class Client:
    cfg = Config()
    mode = "background"
    platform = "macos"
    cmd_id = "c_1"

    def __init__(self):
        self.state = {}
        self.held = set()
        self.typed_line = TypedLine()
        self.prompts = []

    async def label(self, _label):
        pass

    async def emit(self, _event, **_payload):
        pass

    async def request(self, _key, event, _timeout, **payload):
        assert event == "confirm.request"
        self.prompts.append(payload["summary"])
        return False


async def main():
    search = {"role": "AXTextField", "title": "搜索商品", "ancestor": "Search form"}
    message = {"role": "AXTextArea", "title": "输入消息"}
    delete = {"role": "AXButton", "title": "Delete selected"}
    payment = {"role": "AXButton", "title": "OK", "dialog": "Confirm payment"}
    password = {"role": "AXTextField", "subrole": "AXSecureTextField"}
    checks = (
        ("press enter", (), 0.0, (), False),
        ("hold return", (), 0.0, (), False),
        ("press return", (search,), 0.0, (), False),
        ("press return", (search,), float("nan"), (), False),
        ("press return", (message,), 0.0, (), True),
        ("press return", (delete,), 0.0, (), True),
        ("press return", (payment,), float("nan"), (), True),
        ("press return", (password,), 0.0, (), True),
        ("press return", (), 4.0, (), True),
        ("press cmd+return", (), 0.0, (), True),
        ("press return", (), 0.0, ("cmd",), True),
        ("press space", (), 0.0, (), True),
    )
    for line, targets, score, held, asks in checks:
        client = Client()
        gate = WireGate(client, FakeDecider({"risk": score}))
        gate.held.update(held)
        cmd = parse_line(line, width=128, height=96)
        verdict = await gate.finalize(cmd, await gate.assess(cmd, targets=targets))
        assert bool(client.prompts) == asks, (line, targets, score, held, verdict)
        assert verdict.action == ("deny" if asks else "allow"), (line, verdict)
    print(f"PASS {len(checks)} Return and confirmation cases")


if __name__ == "__main__":
    asyncio.run(main())
