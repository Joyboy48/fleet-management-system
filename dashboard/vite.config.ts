import react from '@vitejs/plugin-react';
import { defineConfig } from 'vitest/config';

// `npm run dev` serves the UI with hot reload and proxies API calls to a
// running controller (the compose demo by default), so the browser sees one
// origin, exactly as in production where the controller serves the build.
const controller = process.env.FLEET_API ?? 'http://localhost:8000';
const apiPaths = [
  '/nodes', '/register', '/command', '/remediations', '/runbooks',
  '/chaos', '/events', '/audit', '/health', '/ui', '/alerts',
];

export default defineConfig({
  plugins: [react()],
  server: {
    proxy: Object.fromEntries(apiPaths.map((p) => [p, { target: controller, changeOrigin: true }])),
  },
  build: {
    outDir: 'dist',
    emptyOutDir: true,
    chunkSizeWarningLimit: 800,
  },
  test: {
    environment: 'node',
    include: ['src/**/*.test.ts'],
  },
});
