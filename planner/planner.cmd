@echo off
rem PAP Planner: starts the local server and opens it in the browser (close this window to stop it)
cd /d "%~dp0"
start "" http://localhost:8780
node server.js
pause
