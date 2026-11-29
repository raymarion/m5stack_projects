"""Transcribe one WAV file using a locally downloaded faster-whisper model."""

import sys

from faster_whisper import WhisperModel


def main(model_path, locale, wav_path):
    language = locale.lower().replace("_", "-").split("-", 1)[0]
    model = WhisperModel(model_path, device="cpu", compute_type="int8", local_files_only=True)
    prompt = "以下是简体中文语音备忘录。" if locale.lower().replace("_", "-") in {"zh-cn", "zh-hans"} else None
    segments, _ = model.transcribe(
        wav_path, language=language, vad_filter=True, beam_size=3, initial_prompt=prompt,
    )
    print("".join(segment.text for segment in segments).strip())


if __name__ == "__main__":
    main(*sys.argv[1:])
