#ifndef _AICWF_RX_PREALLOC_H_
#define _AICWF_RX_PREALLOC_H_

extern struct rx_buff *aicwf_prealloc_rxbuff_alloc(spinlock_t *lock);
extern void aicwf_prealloc_rxbuff_free(struct rx_buff *rxbuff, spinlock_t *lock);
extern int aicwf_prealloc_init(void);
extern void aicwf_prealloc_exit(void);
extern int aicwf_rxbuff_size_get(void);

#endif /* _AICWF_RX_PREALLOC_H_ */
