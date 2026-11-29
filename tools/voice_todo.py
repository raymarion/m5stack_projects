"""Transcribe short PCM clips on the Mac and commit them as local todos."""

from contextlib import closing
from datetime import datetime, timezone
import hashlib
from pathlib import Path
import sqlite3
import subprocess
import tempfile
import threading
import wave


SAMPLE_RATE = 16000
SAMPLE_BYTES = 2
MIN_AUDIO_BYTES = SAMPLE_RATE * SAMPLE_BYTES * 3 // 10
MAX_AUDIO_BYTES = SAMPLE_RATE * SAMPLE_BYTES * 12


class VoiceInbox:
    def __init__(self, database, transcriber, locale):
        self.database = database
        self.transcriber = transcriber
        self.locale = locale
        self.busy = threading.Lock()
        database.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        with closing(sqlite3.connect(database)) as db, db:
            db.execute("""
                CREATE TABLE IF NOT EXISTS todos (
                    recording_id TEXT PRIMARY KEY,
                    audio_sha256 TEXT NOT NULL,
                    saved_at TEXT NOT NULL,
                    text TEXT NOT NULL
                )
            """)

    def save(self, recording_id, audio):
        if not self.busy.acquire(blocking=False):
            return 503, "RETRY"
        try:
            return self._save(recording_id, audio)
        finally:
            self.busy.release()

    def _save(self, recording_id, audio):
        digest = hashlib.sha256(audio).hexdigest()
        with closing(sqlite3.connect(self.database)) as db:
            existing = db.execute(
                "SELECT audio_sha256 FROM todos WHERE recording_id = ?", (recording_id,)
            ).fetchone()
            if existing:
                return (200, "SAVED") if existing[0] == digest else (409, "CONFLICT")

            with tempfile.TemporaryDirectory(prefix="deskpet-audio-") as temporary:
                clip = Path(temporary) / "voice.wav"
                with wave.open(str(clip), "wb") as wav:
                    wav.setparams((1, SAMPLE_BYTES, SAMPLE_RATE, 0, "NONE", "not compressed"))
                    wav.writeframes(audio)
                transcript = subprocess.run(
                    [*self.transcriber, self.locale, str(clip)], capture_output=True,
                    encoding="utf-8", errors="replace", timeout=35, check=True,
                ).stdout.strip()

            if not transcript:
                return 422, "NO_SPEECH"

            with db:
                db.execute("INSERT OR IGNORE INTO todos VALUES (?, ?, ?, ?)",
                           (recording_id, digest, datetime.now(timezone.utc).isoformat(timespec="seconds"), transcript))
            saved = db.execute("SELECT audio_sha256 FROM todos WHERE recording_id = ?", (recording_id,)).fetchone()
            return (200, "SAVED") if saved[0] == digest else (409, "CONFLICT")
