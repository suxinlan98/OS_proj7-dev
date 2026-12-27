// SPDX-License-Identifier: BSD-2-Clause
// Strict read-only source file reader locked inside <repoRoot>/src/.

import fs from 'node:fs';
import path from 'node:path';
import type { SourceResponse } from '../shared/protocol.js';

// Cap reads to 512 KiB and restrict to text source/build files under src/.
const MAX_SOURCE_BYTES = 512 * 1024;
const ALLOWED_EXT_RE = /\.(c|h|S|ld|pl|py|sh|md)$|Makefile$/;

export class SourceAccessError extends Error {
  readonly statusCode: number;
  constructor(message: string, statusCode = 400) {
    super(message);
    this.name = 'SourceAccessError';
    this.statusCode = statusCode;
  }
}

export function readRepoSource(
  repoRoot: string,
  relPath: string,
  opts?: {
    startLine?: number;
    endLine?: number;
    highlightStart?: number;
    highlightEnd?: number;
    anchor?: string;
    span?: number;
  }
): SourceResponse {
  if (!relPath || typeof relPath !== 'string' || relPath.includes('\0')) {
    throw new SourceAccessError('Invalid source path', 400);
  }

  const normalized = path.posix.normalize(relPath.replace(/\\/g, '/'));
  if (
    normalized.startsWith('/') ||
    normalized.startsWith('..') ||
    !normalized.startsWith('src/')
  ) {
    throw new SourceAccessError('Source path must stay within src/', 403);
  }

  if (!ALLOWED_EXT_RE.test(normalized)) {
    throw new SourceAccessError('Unsupported source file extension', 403);
  }

  // Canonicalize both src/ and candidate paths so symlinks cannot escape src/.
  const srcRootReal = fs.realpathSync(path.resolve(repoRoot, 'src'));
  const candidate = path.resolve(repoRoot, normalized);
  let targetReal: string;
  try {
    targetReal = fs.realpathSync(candidate);
  } catch {
    throw new SourceAccessError(`Source file not found: ${normalized}`, 404);
  }

  if (targetReal !== srcRootReal && !targetReal.startsWith(srcRootReal + path.sep)) {
    throw new SourceAccessError('Path escapes src/ root', 403);
  }

  const st = fs.statSync(targetReal);
  if (!st.isFile()) {
    throw new SourceAccessError('Target is not a regular file', 403);
  }
  if (st.size > MAX_SOURCE_BYTES) {
    throw new SourceAccessError('Source file exceeds read limit', 413);
  }

  const text = fs.readFileSync(targetReal, 'utf8');
  const allLines = text.split(/\r?\n/);
  const totalLines = allLines.length;

  const finiteInt = (v: number | undefined): number | undefined =>
    typeof v === 'number' && Number.isFinite(v) ? Math.floor(v) : undefined;

  let highlightStart = finiteInt(opts?.highlightStart);
  let highlightEnd = finiteInt(opts?.highlightEnd);

  // Dynamic symbol anchor resolution keeps source highlights accurate across upstream edits.
  const anchor = opts?.anchor?.trim();
  if (anchor && anchor.length <= 128) {
    const idx = allLines.findIndex((line) => line.includes(anchor));
    if (idx >= 0) {
      const spanVal = finiteInt(opts?.span) ?? 32;
      const span = Math.max(1, Math.min(200, spanVal));
      highlightStart = idx + 1;
      highlightEnd = Math.min(totalLines, highlightStart + span - 1);
    }
  }

  const reqStart = finiteInt(opts?.startLine);
  const reqEnd = finiteInt(opts?.endLine);
  let startLine = Math.max(1, Math.min(totalLines, reqStart ?? 1));
  let endLine = Math.max(1, Math.min(totalLines, reqEnd ?? totalLines));

  // If no explicit slice was requested and file is long, focus around highlight window
  if (
    reqStart === undefined &&
    reqEnd === undefined &&
    totalLines > 260 &&
    highlightStart !== undefined
  ) {
    startLine = Math.max(1, highlightStart - 35);
    endLine = Math.min(totalLines, (highlightEnd ?? highlightStart + 40) + 60);
  }

  // Guard against inverted ranges (e.g. reqEnd < reqStart) with an 80-line fallback.
  if (endLine < startLine) {
    endLine = Math.min(totalLines, startLine + 80);
  }

  const lines: Array<{ line: number; text: string }> = [];
  for (let ln = startLine; ln <= endLine; ln++) {
    lines.push({ line: ln, text: allLines[ln - 1] ?? '' });
  }

  return {
    path: normalized,
    totalLines,
    startLine,
    endLine,
    highlightStart,
    highlightEnd,
    lines,
  };
}
