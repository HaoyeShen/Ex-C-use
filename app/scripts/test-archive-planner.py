"""Offline planner tests. Only synthetic pixels and a local fixture server."""
import asyncio
import io
import json
import os
import shutil
import sys
import tempfile
from pathlib import Path

from PIL import Image
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "src"))
from ex_c_use.providers import Frame, Message, ProviderError, StreamTiming, get_provider
from ex_c_use.providers import harness as h

def picture():
    f = io.BytesIO()
    Image.new("RGB", (56, 48), (63, 128, 219)).save(f, "JPEG")
    return Frame(f.getvalue(),56,48,0.0)

def sse():
    events = [
        {"type":"message_start","message":{"id":"fixture","model":"deepseek-flash","usage":{"input_tokens":3,"output_tokens":0}}},
        {"type":"content_block_start","index":0,"content_block":{"type":"text","text":"move 50 60\ndone"}},
        {"type":"content_block_stop","index":0},
        {"type":"message_delta","delta":{"stop_reason":"end_turn"},"usage":{"output_tokens":3}},
        {"type":"message_stop"},
    ]
    return "".join("event: "+e["type"]+"\ndata: "+json.dumps(e)+"\n\n" for e in events).encode()

async def deepseek(root):
    binary = h.find_program("dsh")
    if not binary:
        print("DSH SDK not installed, skipped")
        return
    received = []
    async def endpoint(reader, writer):
        try:
            headers=await reader.readuntil(b"\r\n\r\n")
            size=next(int(l.split(b":",1)[1].strip()) for l in headers.lower().splitlines() if l.startswith(b"content-length:"))
            assert size<12<<20
            body=await reader.readexactly(size)
            if b"POST /v1/files " in headers or b"/files HTTP" in headers:
                assert b"image/jpeg" in body
                writer.write(b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
                await writer.drain()
                return
            rx=json.loads(body)
            tools=rx.get("tools") or []
            print("DSH fixture",headers.splitlines()[0], "tools", [t.get("name") for t in tools], "image", b"image/jpeg" in body)
            received.append((tools, b"image/jpeg" in body, b"fixture-local-only" in body))
            data=sse()
            writer.write(b"HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\nContent-Length: %d\r\n\r\n"%len(data)+data)
            await writer.drain()
        finally:
            writer.close()
    async with await asyncio.start_server(endpoint,"127.0.0.1",0) as server:
        port=server.sockets[0].getsockname()[1]
        env=dict(HOME=str(root),DSH_HOME=str(root/".dsh"),PATH="/usr/bin:/bin:/usr/sbin:/sbin",
                 CFFIXED_USER_HOME=str(root),DSH_TELEMETRY_DISABLED="1",DEEPSEEK_BASE_URL=f"http://127.0.0.1:{port}",
                 DEEPSEEK_API_KEY="fixture-placeholder",DSH_MAX_TOKENS_AS_SUCCESS="false")
        folder=root/"sdk-work"
        folder.mkdir()
        async with asyncio.timeout(18):
            timing=StreamTiming()
            r=await h._deepseek(binary,folder,env,"deepseek-flash","fixture-local-only",[picture()],240,timing,provider="deepseek-official")
        assert r=="move 50 60\ndone" and timing.first_token_at, r[:42]
        assert received==[([],True,True)],received
        assert not list((root/".dsh"/"sessions").rglob("*.jsonl*"))
        print("DSH OK – local image prompt, text-only response, zero tools")

async def claude(root):
    cli=root/"sandbox-claude"
    cli.write_text("""#!/usr/bin/python3
import sys,json
args=sys.argv[1:]
assert '--strict-mcp-config' in args and '--no-session-persistence' in args
assert args[args.index('--tools')+1]==''
assert json.loads(args[args.index('--mcp-config')+1])=={'mcpServers':{}}
obj=json.load(sys.stdin)
assert obj['message']['content'][0]['source']['media_type']=='image/jpeg'
print(json.dumps(dict(subtype='success',is_error=False,result='wait 20')))
""")
    cli.chmod(0o700)
    r=await h._claude(str(cli),root,{'HOME':str(root),'PATH':'/usr/bin:/bin'},"default","test",[picture()],StreamTiming())
    assert r=="wait 20"
    print("Claude Code fixture OK – isolated CLI, image, no tools")

async def main():
    for v in ['archive-external:external','dsh:deepseek-flash','claude-code:default','codex-key:default','chatgpt:default']:
        p = get_provider(v)
        print("adapter",p.name, bool(getattr(p,"codex_bin",None)) if "codex" in v or "chatgpt" in v else "")
        if v.startswith("archive-external"):
            try:
                _ = [m async for m in p.stream([Message("user","demo")])]
                raise AssertionError("external mode invoked a model")
            except ProviderError as exc:
                assert "客户端" in str(exc)
    with tempfile.TemporaryDirectory(prefix="test-harness-",dir=Path.cwd()) as tmp:
        await claude(Path(tmp))
        await deepseek(Path(tmp))

if __name__=='__main__':asyncio.run(main())
