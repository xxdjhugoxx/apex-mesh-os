# Upgrade data for the robot (scripts/apex/robot.sh)

Each folder is the simulator data a released version left behind after first-boot setup (Skip, US Eastern),
made with that version's own simulator (`git archive vX.Y.Z`, `web/build-small`). robot.sh copies it and
runs the current build on it: the "upgrade from X.Y.Z" condition.

The node name in it ("Kaj T-Deck") is the old simulators' demo default, i.e. the owner's saved data in this
test. robot.sh tells the robot to skip that name (APEX_ROBOT_OWN_NAME); every other upstream name still fails.
