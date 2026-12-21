# Online play (experimental, two players)

Both players run the same build, each with their own US ROM. Only button
presses and, at the start, the host's save cross the network.

## Play
1. Host: forward TCP port 7464 to your PC, allow the program in Windows
   Firewall, run `Host Online.bat` and give your friend your public IP.
2. Friend: run `Join Online.bat` and type that address.
3. The game windows open once connected. The host is player 1. The friend
   presses START in a level to join as player 2.

Put both .bat files next to `halberd-recomp.exe`.

## Rules
- Do not change settings or enable patches during a session.
- "DESYNC" in halberd.log means the two games stopped matching. Restart both.
- The host's progress is saved in the data folder under `netplay-host`
  (copied from your solo save the first time).
- Input lag is 4 game updates. The host can change it: `--net-delay 8`
  for a distant friend.
- The connection is not encrypted and has no password: the first matching
  program to connect is accepted. Remove the port forward when you are done.
