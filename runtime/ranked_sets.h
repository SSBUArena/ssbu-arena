/* The switch of Ranked as best-of-3 sets with stage strikes: SSBU_RANKED_SETS=1, or "ranked_sets = on" in graphics.ini (the
 * variable is read first). Off by default: Ranked is one match, nothing is hooked, nothing is sent, all is as without the code. */
#pragma once
int ranked_sets_on(void);   /* any thread; read once */
