"""Check actual configured model tool calling without any hardware access."""
import asyncio
import os
from .intelligence import CompatibleLLM, ReadStatus


async def main():
    base = os.getenv('LLM_BASE_URL')
    model = os.getenv('LLM_MODEL')
    if not base or not model:
        raise SystemExit('Set LLM_BASE_URL and LLM_MODEL first; no model configured.')
    client = CompatibleLLM(base, model, os.getenv('LLM_API_KEY', ''))
    try:
        calls = await client.plan('What is the room temperature?')
        if len(calls) != 1 or calls[0][0] != 'read_status' or ReadStatus.model_validate(calls[0][1]).scope != 'temperature':
            raise RuntimeError('Model did not return expected read-only function call')
        print('PASS: model returned read_status(temperature). No hardware was accessed.')
    except Exception as exc:
        raise SystemExit(f'LLM preflight failed ({type(exc).__name__}). Check model, URL, credentials and tool support.') from None
    finally:
        await client.close()


if __name__ == '__main__':
    asyncio.run(main())
