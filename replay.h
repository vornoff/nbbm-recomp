/* Frame, active-high player bits and system bits, optionally P2, P3 and P4. */
static FILE *replay;
static unsigned next_frame, player_bits[4], system_bits;

static int replay_next(void) {
    char line[256], extra;
    unsigned when;
    if(!fgets(line,sizeof line,replay)) {
        int error=ferror(replay);
        fclose(replay);
        replay=NULL;
        return error!=0;
    }
    memset(player_bits,0,sizeof player_bits);
    int n=sscanf(line,"%u %u %u %u %u %u %c",&when,&player_bits[0],&system_bits,
                 &player_bits[1],&player_bits[2],&player_bits[3],&extra);
    if((n!=3 && n!=6) || when<next_frame || system_bits>127 ||
       (player_bits[0]|player_bits[1]|player_bits[2]|player_bits[3])>255 ||
       (!strchr(line,'\n') && !feof(replay))) {
        fprintf(stderr,"Invalid replay event\n");
        return 1;
    }
    next_frame=when;
    return 0;
}
static int replay_open(const char *path) {
    replay=fopen(path,"r");
    if(!replay) { perror("Replay"); return 1; }
    char header[32];
    if(fgets(header,sizeof header,replay)) {
        if(!strcmp(header,"players=4\n")) board_inputs[5]&=~2;
        else if(!strcmp(header,"service=1\n")) board_inputs[4]&=~0x80;
        else rewind(replay);
    }
    return replay_next();
}
static int replay_events(void) {
    while(replay && board_frames==next_frame) {
        board_inputs[0]=255^player_bits[0];
        board_inputs[1]=255^player_bits[1];
        board_inputs[2]=255^system_bits;
        board_inputs[6]=255^player_bits[2];
        board_inputs[7]=255^player_bits[3];
        if(replay_next()) return 1;
    }
    return 0;
}
