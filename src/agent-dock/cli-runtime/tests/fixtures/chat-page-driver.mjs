import { createInterface } from 'node:readline';

const write = frame => process.stdout.write(JSON.stringify(frame) + '\n');
const notify = (method, params) => write({ event: 'notification', payload: { method, params } });
for await (const line of createInterface({ input: process.stdin })) {
  const { id, method, params } = JSON.parse(line);
  switch (method) {
    case 'open':
      if (params.threadId && params.threadId !== 'fixture-chat') process.exit(1);
      write({ id, result: { thread: { id: 'fixture-chat', history: params.threadId
        ? [{ role: 'assistant', text: 'restored response' }] : [] } } });
      break;
    case 'send':
      if (params.text === 'fixture disconnect') {
        write({ event: 'closed', payload: { code: 'AppServerClosed' } });
        write({ id, error: { code: 'AppServerTimeout' } });
        break;
      }
      if (!['fixture input', 'fixture interrupted'].includes(params.text)) process.exit(2);
      write({ id, result: { id: 'fixture-turn' } });
      notify('item/completed', { item: { type: 'userMessage' } });
      notify('item/agentMessage/delta', { delta: 'new response' });
      if (params.text === 'fixture input') notify('turn/completed', { turn: { id: 'fixture-turn', status: 'completed' } });
      break;
    default:
      write({ id, error: { code: 'UnexpectedFixtureCommand' } });
      break;
  }
}
