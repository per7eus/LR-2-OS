
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define NUM_WRITERS 2
#define NUM_READERS 2
#define MESSAGES_PER_WRITER 5
#define MAX_MESSAGE_SIZE 128

// Структура сообщения
typedef struct {
    DWORD dwSenderId;
    DWORD dwSequence;
    DWORD dwDataSize;
    BYTE data[MAX_MESSAGE_SIZE];
} MESSAGE;

// Узел односвязного списка
typedef struct QueueNode {
    MESSAGE message;
    struct QueueNode* next;
} QueueNode;

// Очередь сообщений
typedef struct {
    QueueNode* head;
    QueueNode* tail;
    DWORD dwCount;
    HANDLE hHeap;
} MESSAGE_QUEUE;

// Глобальная очередь
MESSAGE_QUEUE g_Queue;

// Количество активных писателей
volatile LONG g_lActiveWriters = NUM_WRITERS;

// Инициализация очереди
BOOL InitQueue(MESSAGE_QUEUE* pQueue) {
    pQueue->head = NULL;
    pQueue->tail = NULL;
    pQueue->dwCount = 0;
    pQueue->hHeap = GetProcessHeap();

    return (pQueue->hHeap != NULL);
}

// Добавление сообщения в очередь
BOOL PushMessage(MESSAGE_QUEUE* pQueue, const MESSAGE* pMessage) {
    QueueNode* pNode;

    pNode = (QueueNode*)HeapAlloc(
        pQueue->hHeap,
        HEAP_ZERO_MEMORY,
        sizeof(QueueNode)
    );

    if (pNode == NULL) {
        return FALSE;
    }

    CopyMemory(&pNode->message, pMessage, sizeof(MESSAGE));
    pNode->next = NULL;

    if (pQueue->tail == NULL) {
        pQueue->head = pNode;
        pQueue->tail = pNode;
    }
    else {
        pQueue->tail->next = pNode;
        pQueue->tail = pNode;
    }

    pQueue->dwCount++;

    return TRUE;
}

// Извлечение сообщения из очереди
BOOL PopMessage(MESSAGE_QUEUE* pQueue, MESSAGE* pMessage) {
    QueueNode* pNode;

    if (pQueue->head == NULL) {
        return FALSE;
    }

    pNode = pQueue->head;

    CopyMemory(pMessage, &pNode->message, sizeof(MESSAGE));

    pQueue->head = pNode->next;

    if (pQueue->head == NULL) {
        pQueue->tail = NULL;
    }

    pQueue->dwCount--;

    HeapFree(pQueue->hHeap, 0, pNode);

    return TRUE;
}

// Освобождение памяти очереди
void DestroyQueue(MESSAGE_QUEUE* pQueue) {
    QueueNode* pNode;
    QueueNode* pNext;

    pNode = pQueue->head;

    while (pNode != NULL) {
        pNext = pNode->next;
        HeapFree(pQueue->hHeap, 0, pNode);
        pNode = pNext;
    }

    pQueue->head = NULL;
    pQueue->tail = NULL;
    pQueue->dwCount = 0;
}

// Поток-писатель
DWORD WINAPI WriterThread(LPVOID lpParam) {
    DWORD dwWriterId = (DWORD)(ULONG_PTR)lpParam;
    DWORD i;

    for (i = 1; i <= MESSAGES_PER_WRITER; i++) {
        MESSAGE message;

        ZeroMemory(&message, sizeof(MESSAGE));

        message.dwSenderId = dwWriterId;
        message.dwSequence = i;

        sprintf_s(
            (char*)message.data,
            MAX_MESSAGE_SIZE,
            "Message %lu from writer %lu",
            i,
            dwWriterId
        );

        message.dwDataSize =
            (DWORD)strlen((char*)message.data) + 1;

        if (PushMessage(&g_Queue, &message)) {
            printf(
                "[Writer %lu] Added: %s\n",
                dwWriterId,
                message.data
            );
        }
        else {
            printf("[Writer %lu] Memory allocation error!\n",
                dwWriterId);
        }

        Sleep(100);
    }

    InterlockedDecrement(&g_lActiveWriters);

    printf("[Writer %lu] Finished\n", dwWriterId);

    return 0;
}

// Поток-читатель
DWORD WINAPI ReaderThread(LPVOID lpParam) {
    DWORD dwReaderId = (DWORD)(ULONG_PTR)lpParam;
    MESSAGE message;

    while (TRUE) {

        if (PopMessage(&g_Queue, &message)) {

            printf(
                "[Reader %lu] Received from writer %lu: %s\n",
                dwReaderId,
                message.dwSenderId,
                message.data
            );

        }
        else {

            if (InterlockedCompareExchange(
                &g_lActiveWriters, 0, 0) == 0) {

                if (g_Queue.head == NULL) {
                    break;
                }
            }

            Sleep(50);
        }
    }

    printf("[Reader %lu] Finished\n", dwReaderId);

    return 0;
}

// Главная функция
int main(void) {
    HANDLE hWriters[NUM_WRITERS];
    HANDLE hReaders[NUM_READERS];

    DWORD i;

    if (!InitQueue(&g_Queue)) {
        printf("Queue initialization error!\n");
        return 1;
    }

    printf("=== Message Queue WITHOUT Critical Section ===\n\n");

    // Создание потоков-писателей
    for (i = 0; i < NUM_WRITERS; i++) {
        hWriters[i] = CreateThread(
            NULL,
            0,
            WriterThread,
            (LPVOID)(ULONG_PTR)(i + 1),
            0,
            NULL
        );

        if (hWriters[i] == NULL) {
            printf("Writer thread creation error!\n");
            return 1;
        }
    }

    // Создание потоков-читателей
    for (i = 0; i < NUM_READERS; i++) {
        hReaders[i] = CreateThread(
            NULL,
            0,
            ReaderThread,
            (LPVOID)(ULONG_PTR)(i + 1),
            0,
            NULL
        );

        if (hReaders[i] == NULL) {
            printf("Reader thread creation error!\n");
            return 1;
        }
    }

    // Ожидание завершения писателей
    WaitForMultipleObjects(
        NUM_WRITERS,
        hWriters,
        TRUE,
        INFINITE
    );

    // Ожидание завершения читателей
    WaitForMultipleObjects(
        NUM_READERS,
        hReaders,
        TRUE,
        INFINITE
    );

    // Закрытие дескрипторов писателей
    for (i = 0; i < NUM_WRITERS; i++) {
        CloseHandle(hWriters[i]);
    }

    // Закрытие дескрипторов читателей
    for (i = 0; i < NUM_READERS; i++) {
        CloseHandle(hReaders[i]);
    }

    printf("\n=== All threads finished ===\n");

    printf("Messages remaining: %lu\n", g_Queue.dwCount);

    DestroyQueue(&g_Queue);

    return 0;
}
