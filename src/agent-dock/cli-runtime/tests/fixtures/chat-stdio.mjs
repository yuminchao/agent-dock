import { createInterface } from 'node:readline';

for await (const line of createInterface({ input: process.stdin })) {
  process.stdout.write(line.toUpperCase() + '\n');
  if (line === 'second') break;
}
process.stdin.pause();
