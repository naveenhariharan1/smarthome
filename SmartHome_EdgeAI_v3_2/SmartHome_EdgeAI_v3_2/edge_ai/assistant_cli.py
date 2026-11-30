"""Local development CLI for the authenticated assistant API."""
import argparse
import base64
import os
from pathlib import Path
import httpx
from backend.protocol import VoiceResult


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('text', nargs='?')
    parser.add_argument('--url', default='http://127.0.0.1:8000/smarthome')
    parser.add_argument('--audio', type=Path, help='Optional output WAV file')
    args = parser.parse_args()
    url = httpx.URL(args.url)
    if not url.host or url.userinfo or url.query or url.fragment or (url.scheme != 'https' and not (url.scheme == 'http' and url.host in ('127.0.0.1','localhost','::1'))):
        parser.error('Use trusted HTTPS or loopback HTTP only.')
    token = os.getenv('APP_TOKEN')
    if not token:
        parser.error('Set APP_TOKEN in this terminal.')
    with httpx.Client(base_url=str(url).rstrip('/')+'/',headers={'Authorization':'Bearer '+token},timeout=45,follow_redirects=False,trust_env=False) as client:
        def run(text):
            try:
                res = client.post('assistant',json={'text':text})
                res.raise_for_status()
                reply = VoiceResult.model_validate(res.json())
                print(reply.action)
                if args.audio:
                    args.audio.write_bytes(base64.b64decode(reply.audio_wav_b64))
                    print(f'WAV saved: {args.audio}')
            except (httpx.HTTPError, ValueError) as exc:
                print(f'Assistant request failed ({type(exc).__name__}); outcome may be unknown. Check state before retrying.')
        if args.text:
            run(args.text)
        else:
            print('SmartHome assistant. Commands may operate connected hardware. Type exit to quit.')
            while True:
                try: text = input('You: ').strip()
                except (EOFError, KeyboardInterrupt): break
                if text.lower() == 'exit': break
                if text: run(text)

if __name__ == '__main__':
    main()
