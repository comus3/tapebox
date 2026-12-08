/* engine: the one process that holds the sound: a node on PipeWire with three stereo inputs (microphone,
 * call, other sounds), the mixer, the recording, and a socket the window and the commands talk to. */
#ifndef TB_ENGINE_H
#define TB_ENGINE_H

/* runs until asked to quit, or until nobody needs it; the process' exit status */
int tb_engine_main(void);

#endif
