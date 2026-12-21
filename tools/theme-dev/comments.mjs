// Parse only. Never import or execute theme code. Work in JS string offsets,
// including for non-BMP characters, and keep a separator across each comment.
import {parse} from 'acorn';
import {readFileSync} from 'node:fs';

const source = readFileSync(0, 'utf8');
const comments = [];
parse(source, {ecmaVersion: 'latest', sourceType: 'module', onComment: comments});
let offset = 0;
const parts = [];
for (const {start, end} of comments) {
  parts.push(source.slice(offset, start), ' ');
  offset = end;
}
process.stdout.write(parts.join('') + source.slice(offset));
