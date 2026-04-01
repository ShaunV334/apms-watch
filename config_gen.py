#!/usr/bin/env python3
"""Generate config.h from .env file."""
import os
from pathlib import Path
from dotenv import load_dotenv

def generate_config():
    # Load .env from project root
    env_path = Path(__file__).parent / ".env"
    load_dotenv(env_path)

    project_id = os.getenv("FIREBASE_PROJECT_ID", "").strip()
    api_key = os.getenv("FIREBASE_API_KEY", "").strip()

    if not project_id or not api_key:
        raise ValueError("FIREBASE_PROJECT_ID and FIREBASE_API_KEY must be set in .env")

    # Generate config.h
    config_h = f'''#pragma once
// Auto-generated from .env – do not edit manually

#define FIREBASE_PROJECT_ID  "{project_id}"
#define FIREBASE_API_KEY     "{api_key}"
'''

    output_path = Path(__file__).parent / "main" / "config.h"
    output_path.write_text(config_h)
    print(f"✓ Generated {output_path}")

if __name__ == "__main__":
    generate_config()
